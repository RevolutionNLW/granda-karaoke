# Song Sharing: one-time set-up

Song Sharing sends finished songs from the Mac where the Song Maker runs to the laptop
where songs are sung, through a private Cloudflare R2 bucket. It is separate from program
updates. Only the finished playback files (MP3, CD+G, modern lyrics) and a small description
are sent; recordings, voices, projects, models and caches never are.

## 1. Cloudflare (once, in a web browser)

1. Sign in to (or create) a Cloudflare account and open **R2 Object Storage**. Cloudflare
   asks for a payment method before R2 can be used, even within the free allowance
   (10 GB stored, 1 million uploads and 10 million downloads a month, no charge for
   downloads).
2. **Create bucket**: any name (for example `fks-songs`), automatic location. Leave public
   access **off** (no r2.dev address, no custom domain).
3. Note the **Account ID** shown on the R2 overview page (32 letters and digits).
4. **Manage R2 API Tokens > Create API token**, twice:
   - "FKS Mac": permission **Object Read & Write**, only this bucket. Keep its Access Key
     ID and Secret Access Key for step 2.
   - "FKS Laptop": permission **Object Read only**, only this bucket. Keep its Access Key
     ID and Secret Access Key for step 3.
   Each secret is shown once by Cloudflare.

## 2. The Mac

Settings > Song Sharing: enter the Account ID, the bucket name and the **read-write** key,
then **Save**. The first Save makes the song signing key and keeps it, with the secret, in
this Mac's Keychain. **Test Connection** should say "Connected. No songs have been sent yet."

Then **Make Frankie's Connection File…**: enter the **read-only** key and save the file. It
contains the read-only key and the public half of the signing key, never the private key.

## 3. The laptop

Copy the connection file to the laptop (a USB stick is fine), then Settings > Song Sharing >
**Connect…** and choose it. Say yes to deleting the file. The main window now has
**Check for New Songs**.

## Sending songs from then on

- In the Song Maker, **Finish & Push** saves the song and sends it; **Finish** only saves it.
- On the Songs page, **Push to Frankie's Laptop** sends a saved song; after a change it says
  **Push Update**. Each push is a new version of the same song: corrected words or timing, a
  new original key, or new music all arrive as an update, never as a second copy.
- "Sent to Frankie" appears only when the storage has confirmed the upload. If something
  fails, nothing changes for Frankie and the push can simply be repeated.
- The manual **Export for Frankie's Laptop** still works as before.

## What Frankie sees

The program may show **New Songs (2)** a little after it starts. Pressing it (or **Check for
New Songs**) lists each song as **New** or **Updated**, ticked, with **Download**. Downloaded
songs go into the "Karaoke Songs Received" folder in his Music folder, which joins the
library by itself; his own music folders are never changed. An updated song keeps its place
in playlists and its Key/Tempo. A song changed on the laptop is shown as "Changed on this
computer", unticked, and replaced only if he ticks it and says yes. Songs are never deleted
from the laptop because they were removed from the bucket. Downloaded songs play without
the internet.

## If the Mac's signing key is lost

Songs already on the laptop keep working. To send again, a new bucket (or an emptied one) and
a new connection file for the laptop are needed, because the laptop accepts only song lists
signed with the key it was given.
