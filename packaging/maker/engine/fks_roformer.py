# Mel-Band RoFormer vocal separation, inference only, for the Song Maker
# engine ("ensemble" music: fks_separate.py).
#
# The network is Mel-Band RoFormer (Wang et al., 2023) as implemented in
# ZFTurbo's Music-Source-Separation-Training (MIT licence, commit
# bb773113b6c897491f163dc798f12287b333639f, models/bs_roformer/
# mel_band_roformer.py and attend.py; itself after lucidrains' BS-RoFormer,
# MIT). The weights are Kimberley Jensen's vocal model (MelBandRoformer.ckpt,
# MIT licence; setup-maker-engine.sh checks its SHA-256). Only what inference
# with those weights needs is kept here; the layer names match the checkpoint
# exactly, so it loads strictly. Two dependencies of the original are not
# needed: librosa (the mel filter bank is torchaudio's, the same Slaney
# filters) and rotary-embedding-torch (the same rotation, written out; its
# frequencies come from the checkpoint).
#
# MIT License, Copyright (c) 2024 Roman Solovyev (ZFTurbo)
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

import torch
import torch.nn.functional as F
from torch import nn

# Kimberley Jensen's vocal model (config_vocals_mel_band_roformer_kj.yaml).
KJ_VOCALS = dict(dim=384, depth=6, num_bands=60, dim_head=64, heads=8,
                 n_fft=2048, hop_length=441, win_length=2048, mask_estimator_depth=2)
CHUNK = 352800          # 8 s at 44.1 kHz, as trained
OVERLAP = 2             # chunks a sample is in (half a chunk apart)
SAMPLE_RATE = 44100


class RMSNorm(nn.Module):
    def __init__(self, dim):
        super().__init__()
        self.scale = dim ** 0.5
        self.gamma = nn.Parameter(torch.ones(dim))

    def forward(self, x):
        return F.normalize(x, dim=-1) * self.scale * self.gamma


class FeedForward(nn.Module):
    def __init__(self, dim, mult=4):
        super().__init__()
        inner = int(dim * mult)
        self.net = nn.Sequential(RMSNorm(dim), nn.Linear(dim, inner), nn.GELU(), nn.Dropout(0.),
                                 nn.Linear(inner, dim), nn.Dropout(0.))

    def forward(self, x):
        return self.net(x)


class Rotary(nn.Module):
    """rotary-embedding-torch's RotaryEmbedding (theta 10000, pairs
    interleaved), sequence on the second last dimension."""

    def __init__(self, dim):
        super().__init__()
        self.freqs = nn.Parameter(1. / (10000 ** (torch.arange(0, dim, 2)[:dim // 2].float() / dim)),
                                  requires_grad=False)

    def forward(self, t):
        n = t.shape[-2]
        pos = torch.arange(n, device=t.device, dtype=t.dtype)
        angles = torch.einsum('n,f->nf', pos.type(self.freqs.dtype), self.freqs).repeat_interleave(2, dim=-1)
        pairs = t.unflatten(-1, (-1, 2))
        half = torch.stack((-pairs[..., 1], pairs[..., 0]), dim=-1).flatten(-2)
        return (t * angles.cos() + half * angles.sin()).type(t.dtype)


class Attention(nn.Module):
    def __init__(self, dim, heads, dim_head, rotary):
        super().__init__()
        self.heads = heads
        inner = heads * dim_head
        self.rotary_embed = rotary
        self.norm = RMSNorm(dim)
        self.to_qkv = nn.Linear(dim, inner * 3, bias=False)
        self.to_gates = nn.Linear(dim, heads)
        self.to_out = nn.Sequential(nn.Linear(inner, dim, bias=False), nn.Dropout(0.))

    def forward(self, x):
        x = self.norm(x)
        b, n, _ = x.shape
        q, k, v = self.to_qkv(x).view(b, n, 3, self.heads, -1).permute(2, 0, 3, 1, 4)
        q, k = self.rotary_embed(q), self.rotary_embed(k)
        out = F.scaled_dot_product_attention(q, k, v)
        out = out * self.to_gates(x).transpose(1, 2).unsqueeze(-1).sigmoid()
        return self.to_out(out.transpose(1, 2).reshape(b, n, -1))


class Transformer(nn.Module):
    def __init__(self, dim, depth, heads, dim_head, rotary):
        super().__init__()
        self.layers = nn.ModuleList([nn.ModuleList([Attention(dim, heads, dim_head, rotary), FeedForward(dim)])
                                     for _ in range(depth)])
        self.norm = RMSNorm(dim)

    def forward(self, x):
        for attn, ff in self.layers:
            x = attn(x) + x
            x = ff(x) + x
        return self.norm(x)


class BandSplit(nn.Module):
    def __init__(self, dim, dim_inputs):
        super().__init__()
        self.dim_inputs = dim_inputs
        self.to_features = nn.ModuleList([nn.Sequential(RMSNorm(d), nn.Linear(d, dim)) for d in dim_inputs])

    def forward(self, x):
        return torch.stack([net(part) for part, net in zip(x.split(self.dim_inputs, dim=-1), self.to_features)],
                           dim=-2)


def mlp(dim_in, dim_out, dim_hidden, depth):
    dims = (dim_in, *((dim_hidden,) * depth), dim_out)
    layers = []
    for i, (a, b) in enumerate(zip(dims[:-1], dims[1:])):
        layers.append(nn.Linear(a, b))
        if i < len(dims) - 2:
            layers.append(nn.Tanh())
    return nn.Sequential(*layers)


class MaskEstimator(nn.Module):
    def __init__(self, dim, dim_inputs, depth, expansion=4):
        super().__init__()
        self.to_freqs = nn.ModuleList([nn.Sequential(mlp(dim, d * 2, dim * expansion, depth), nn.GLU(dim=-1))
                                       for d in dim_inputs])

    def forward(self, x):
        return torch.cat([net(band) for band, net in zip(x.unbind(dim=-2), self.to_freqs)], dim=-1)


def slaney_mel_bands(num_bands, n_fft, sample_rate):
    """Which STFT bins each mel band covers: librosa.filters.mel (Slaney
    scale and area normalisation) as the original uses, from torchaudio."""
    import torchaudio
    fb = torchaudio.functional.melscale_fbanks(n_fft // 2 + 1, 0., sample_rate / 2, num_bands, sample_rate,
                                               norm='slaney', mel_scale='slaney').T  # (bands, bins)
    fb[0][0] = 1.    # as the original: the lowest bin and the highest
    fb[-1, -1] = 1.  # always belong to a band
    return fb > 0


class MelBandRoformer(nn.Module):
    def __init__(self, dim, depth, num_bands, dim_head, heads, n_fft, hop_length, win_length,
                 mask_estimator_depth):
        super().__init__()
        self.layers = nn.ModuleList()
        for _ in range(depth):
            self.layers.append(nn.ModuleList([Transformer(dim, 1, heads, dim_head, Rotary(dim_head)),
                                              Transformer(dim, 1, heads, dim_head, Rotary(dim_head))]))
        self.stft = dict(n_fft=n_fft, hop_length=hop_length, win_length=win_length, normalized=False)
        self.win_length = win_length
        bands = slaney_mel_bands(num_bands, n_fft, SAMPLE_RATE)
        assert bands.any(dim=0).all()
        freqs = n_fft // 2 + 1
        indices = torch.arange(freqs).expand(num_bands, freqs)[bands]
        indices = (indices.unsqueeze(-1) * 2 + torch.arange(2)).flatten()  # stereo: channels interleaved
        self.register_buffer('freq_indices', indices, persistent=False)
        self.register_buffer('num_bands_per_freq', bands.sum(dim=0), persistent=False)
        dims = tuple(2 * f * 2 for f in bands.sum(dim=1).tolist())
        self.band_split = BandSplit(dim, dims)
        self.mask_estimators = nn.ModuleList([MaskEstimator(dim, dims, mask_estimator_depth)])

    def forward(self, audio):
        """(batch, 2, samples) -> the voice, (batch, 2, samples')."""
        b, channels, _ = audio.shape
        window = torch.hann_window(self.win_length, device=audio.device)
        spec = torch.stft(audio.reshape(b * channels, -1), **self.stft, window=window, return_complex=True)
        spec = torch.view_as_real(spec)                                   # (b s) f t c
        spec = spec.view(b, channels, *spec.shape[1:])                    # b s f t c
        spec = spec.permute(0, 2, 1, 3, 4).reshape(b, -1, *spec.shape[3:])  # b (f s) t c
        x = spec[torch.arange(b, device=audio.device)[..., None], self.freq_indices]  # b f t c
        x = x.permute(0, 2, 1, 3).reshape(b, x.shape[2], -1)              # b t (f c)
        x = self.band_split(x)                                            # b t bands d
        for time_t, freq_t in self.layers:
            t, bands = x.shape[1], x.shape[2]
            x = x.transpose(1, 2).reshape(b * bands, t, -1)
            x = time_t(x).view(b, bands, t, -1).transpose(1, 2).reshape(b * t, bands, -1)
            x = freq_t(x).view(b, t, bands, -1)
        mask = self.mask_estimators[0](x)                                  # b t (f c)
        mask = mask.view(b, mask.shape[1], -1, 2).permute(0, 2, 1, 3)      # b f t c
        spec = torch.view_as_complex(spec.contiguous())                    # b (f s) t
        mask = torch.view_as_complex(mask.contiguous()).type(spec.dtype)
        index = self.freq_indices.view(1, -1, 1).expand(b, -1, spec.shape[-1])
        summed = torch.zeros_like(spec).scatter_add_(1, index, mask)
        denom = self.num_bands_per_freq.repeat_interleave(channels).view(-1, 1)
        spec = spec * (summed / denom.clamp(min=1e-8))
        spec = spec.view(b, -1, channels, spec.shape[-1]).transpose(1, 2).reshape(b * channels, -1, spec.shape[-1])
        spec[:, 0] = 0.  # no DC
        voice = torch.istft(spec, **self.stft, window=window, return_complex=False)
        return voice.view(b, channels, -1)


def load(checkpoint, device):
    model = MelBandRoformer(**KJ_VOCALS)
    model.load_state_dict(torch.load(checkpoint, map_location='cpu', weights_only=True), strict=True)
    return model.to(device).eval()


def separate_voice(model, mix, device, progress=None):
    """mix: float32 (2, samples) tensor -> the voice, the same shape.
    Chunks of 8 s, half a chunk apart, each faded in and out over a tenth of
    a chunk and averaged where they overlap."""
    step = CHUNK // OVERLAP
    fade = CHUNK // 10
    window = torch.ones(CHUNK)
    window[:fade] = torch.linspace(0, 1, fade)
    window[-fade:] = torch.linspace(1, 0, fade)
    pad = CHUNK - step
    length = mix.shape[1]
    mode = 'reflect' if length > pad + CHUNK else 'constant'
    padded = F.pad(mix.unsqueeze(0), (pad, pad + CHUNK), mode=mode).squeeze(0)
    out = torch.zeros_like(padded)
    weight = torch.zeros(padded.shape[1])
    starts = range(0, padded.shape[1] - CHUNK + 1, step)
    with torch.inference_mode():
        for i, start in enumerate(starts):
            voice = model(padded[:, start:start + CHUNK].unsqueeze(0).to(device))
            voice = voice.reshape(2, -1)[:, :CHUNK].float().cpu()
            out[:, start:start + voice.shape[1]] += voice * window[:voice.shape[1]]
            weight[start:start + voice.shape[1]] += window[:voice.shape[1]]
            if progress:
                progress((i + 1) / len(starts))
    return (out / weight.clamp(min=1e-8))[:, pad:pad + length]
