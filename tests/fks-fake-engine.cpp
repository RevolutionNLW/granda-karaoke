// Stands in for the Song Maker engine's two processes in tests (no AI
// models, any platform):
//   as the separator (arguments contain --mix): writes vocals.wav and
//   instrumental.wav (copies of the mix; the instrumental at half the level
//   for --instrumental stems, a quarter for roformer) into --out, reporting progress as JSON lines;
//   as whisper.cpp (arguments contain -ojf): writes "<-of>.json" with a
//   few timed words and prints "progress = 100%" to stderr.
// FKS_FAKE_ENGINE chooses the behaviour: ok (default), error, crash, hang,
// whisper-error, whisper-hang (the last two: only the listening step),
// hallucinate (hears "Jack", a word that is not sung, in the middle and
// after the last word).
// Every whisper.cpp run writes its arguments to "<-of>.args.txt".
// Listening to a part (whisper.cpp on part-<n>.wav: listening again, or timing
// the words of lines placed by hand) hears what FKS_FAKE_PART_WORDS says, as
// "word:fromMs:toMs,..." in the part's own time; "error" fails, "hang" never
// ends. Unset: the same words as the whole song.
//   as the word timer (arguments contain --vocals): reads the lines' words
//   from --words and writes --out with line l starting at 1000 + 3000 l ms
//   plus FKS_FAKE_ALIGN_SHIFT, each word 400 ms after the one before (score
//   0.9). FKS_FAKE_ALIGN: ok (default), error, hang, unsure (every score
//   0.01, no word heard), missing (says it is done but writes nothing).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string argAfter(const std::vector<std::string>& args, const std::string& name)
{
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == name)
            return args[i + 1];
    }
    return {};
}

bool copyFile(const std::string& from, const std::string& to)
{
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary);
    out << in.rdbuf();
    return in.good() || in.eof();
}

// A copy of a 16-bit PCM WAV at a level divided by divisor (so the music made
// one way can be told from the music made another way).
bool copyDivided(const std::string& from, const std::string& to, int divisor)
{
    std::ifstream in(from, std::ios::binary);
    std::string wav((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::size_t at = 12;
    while (at + 8 <= wav.size()) {
        const std::size_t size = static_cast<unsigned char>(wav[at + 4]) | static_cast<unsigned char>(wav[at + 5]) << 8
                                 | static_cast<unsigned char>(wav[at + 6]) << 16
                                 | static_cast<std::size_t>(static_cast<unsigned char>(wav[at + 7])) << 24;
        if (wav.compare(at, 4, "data") == 0) {
            for (std::size_t i = at + 8; i + 1 < std::min(wav.size(), at + 8 + size); i += 2) {
                const auto sample = static_cast<short>(static_cast<unsigned char>(wav[i])
                                                       | static_cast<unsigned char>(wav[i + 1]) << 8);
                const auto less = static_cast<unsigned short>(sample / divisor);
                wav[i] = static_cast<char>(less & 0xFF);
                wav[i + 1] = static_cast<char>(less >> 8);
            }
            break;
        }
        at += 8 + size + (size & 1);
    }
    std::ofstream out(to, std::ios::binary);
    out << wav;
    return out.good();
}

// The number of words in each line of the word timer's input
// ({"lines":[["word",...],...]}): enough JSON for the test's own file.
std::vector<int> wordsPerLine(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<int> lines;
    int depth = 0;
    bool inString = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (inString) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                inString = false;
            continue;
        }
        if (c == '"') {
            inString = true;
            if (depth == 2)
                ++lines.back();
        } else if (c == '[') {
            ++depth;
            if (depth == 2)
                lines.push_back(0);
        } else if (c == ']') {
            --depth;
        }
    }
    return lines;
}

int timeWords(const std::vector<std::string>& args)
{
    const char* alignValue = std::getenv("FKS_FAKE_ALIGN");
    const std::string mode = alignValue ? alignValue : "ok";
    const char* shiftValue = std::getenv("FKS_FAKE_ALIGN_SHIFT");
    const long shift = shiftValue ? std::stol(shiftValue) : 0;
    std::cout << "{\"progress\": 0.1}" << std::endl;
    if (mode == "hang") {
        std::this_thread::sleep_for(std::chrono::seconds(120));
        return 0;
    }
    if (mode == "error") {
        std::cout << "{\"error\": \"the word timer failed (out of memory)\"}" << std::endl;
        return 4;
    }
    if (mode != "missing") {
        const std::vector<int> lines = wordsPerLine(argAfter(args, "--words"));
        std::ofstream out(argAfter(args, "--out"));
        out << R"({"format":1,"model":"fake","frameMs":20,"lines":[)";
        for (std::size_t l = 0; l < lines.size(); ++l) {
            out << (l ? "," : "") << R"({"words":[)";
            for (int w = 0; w < lines[l]; ++w) {
                const long start = 1000 + 3000 * long(l) + 400 * w + shift;
                out << (w ? "," : "") << R"({"start":)" << start << R"(,"end":)" << start + 350 << R"(,"score":)"
                    << (mode == "unsure" ? "0.01" : "0.9") << "}";
            }
            out << "]}";
        }
        out << "]}";
    }
    std::cout << "{\"progress\": 1.0}" << std::endl;
    std::cout << "{\"done\": true}" << std::endl;
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::vector<std::string> args(argv + 1, argv + argc);
    const char* modeValue = std::getenv("FKS_FAKE_ENGINE");
    const std::string mode = modeValue ? modeValue : "ok";
    const bool separating = !argAfter(args, "--mix").empty();
    if (!argAfter(args, "--vocals").empty())
        return timeWords(args);

    if (mode == "hang" || (mode == "whisper-hang" && !separating)) {
        std::cout << "{\"progress\": 0.1}" << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(120));
        return 0;
    }
    if (mode == "crash") {
#ifdef _WIN32
        std::_Exit(3);  // abort() can open an error dialog on Windows
#else
        std::abort();
#endif
    }

    if (separating) {
        // The cleanest music needs the RoFormer weights (fks_separate.py).
        const std::string way = argAfter(args, "--instrumental");
        if (way == "ensemble" || way == "roformer") {
            const std::string weights = argAfter(args, "--roformer");
            if (weights.empty() || !std::ifstream(weights)) {
                std::cout << "{\"error\": \"the cleaner music needs the RoFormer weights (--roformer)\"}" << std::endl;
                return 2;
            }
        }
        if (mode == "error") {
            std::cout << "{\"error\": \"the separation failed (out of memory)\"}" << std::endl;
            return 4;
        }
        for (int i = 1; i <= 4; ++i) {
            std::cout << "{\"progress\": " << i * 0.25 << "}" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        const std::string out = argAfter(args, "--out");
        const std::string mix = argAfter(args, "--mix");
        // The model's own instruments: the music at half the level; RoFormer
        // alone: at a quarter (each told apart from the others).
        const int divisor = way == "stems" ? 2 : way == "roformer" ? 4 : 1;
        if (!copyFile(mix, out + "/vocals.wav")
            || !(divisor > 1 ? copyDivided(mix, out + "/instrumental.wav", divisor)
                             : copyFile(mix, out + "/instrumental.wav")))
            return 5;
        std::cout << "{\"done\": true, \"device\": \"fake\"}" << std::endl;
        return 0;
    }

    // whisper.cpp
    {
        // What whisper.cpp was asked to do, for the tests (one per line).
        std::ofstream asked(argAfter(args, "-of") + ".args.txt");
        for (std::size_t i = 1; i < args.size(); ++i)
            asked << args[i] << "\n";
    }
    // (A part is cut out to part-<n>.wav; the whole song is vocals16k.wav.)
    const std::string input = argAfter(args, "-f");
    const std::size_t slash = input.find_last_of("/\\");
    const bool part = input.compare(slash == std::string::npos ? 0 : slash + 1, 5, "part-") == 0;
    const char* partValue = std::getenv("FKS_FAKE_PART_WORDS");
    if (part && partValue) {
        const std::string partWords = partValue;
        if (partWords == "error") {
            std::cerr << "error: failed to read audio" << std::endl;
            return 3;
        }
        if (partWords == "hang") {
            std::this_thread::sleep_for(std::chrono::seconds(120));
            return 0;
        }
        std::ofstream json(argAfter(args, "-of") + ".json");
        json << R"({"transcription":[{"tokens":[)";
        std::stringstream list(partWords);
        std::string item;
        bool first = true;
        while (std::getline(list, item, ',')) {
            const auto a = item.find(':'), b = item.rfind(':');
            if (a == std::string::npos || a == b)
                continue;
            const std::string word = item.substr(0, a);
            const long from = std::stol(item.substr(a + 1, b - a - 1)), to = std::stol(item.substr(b + 1));
            json << (first ? "" : ",") << R"({"text":" )" << word << R"(","offsets":{"from":)" << from
                 << R"(,"to":)" << to << R"(},"t_dtw":)" << from / 10 << "}";
            first = false;
        }
        json << "]}]}";
        std::cerr << "whisper_print_progress_callback: progress = 100%" << std::endl;
        return 0;
    }
    if (mode == "error" || mode == "whisper-error") {
        std::cerr << "error: failed to read audio" << std::endl;
        return 3;
    }
    const std::string base = argAfter(args, "-of");
    // The second listening, to check the words (a wider search): hears what
    // FKS_FAKE_CHECK_WORDS says ("word:fromMs:toMs,..."; "error" fails,
    // "hang" never ends).
    const char* checkValue = std::getenv("FKS_FAKE_CHECK_WORDS");
    if (checkValue && std::find(args.begin(), args.end(), "-bs") != args.end()) {
        const std::string checkWords = checkValue;
        if (checkWords == "error") {
            std::cerr << "error: failed to read audio" << std::endl;
            return 3;
        }
        if (checkWords == "hang") {
            std::this_thread::sleep_for(std::chrono::seconds(120));
            return 0;
        }
        std::ofstream json(base + ".json");
        json << R"({"transcription":[{"offsets":{"from":0,"to":10000},"tokens":[)";
        std::stringstream list(checkWords);
        std::string item;
        bool first = true;
        while (std::getline(list, item, ',')) {
            const auto a = item.find(':'), b = item.rfind(':');
            if (a == std::string::npos || a == b)
                continue;
            const long from = std::stol(item.substr(a + 1, b - a - 1)), to = std::stol(item.substr(b + 1));
            json << (first ? "" : ",") << R"({"text":" )" << item.substr(0, a) << R"(","offsets":{"from":)" << from
                 << R"(,"to":)" << to << R"(},"t_dtw":)" << from / 10 << R"(,"p":0.9})";
            first = false;
        }
        json << "]}]}";
        std::cerr << "whisper_print_progress_callback: progress = 100%" << std::endl;
        return 0;
    }
    std::ofstream json(base + ".json");
    if (mode == "hallucinate") {
        json << R"({"transcription":[{"tokens":[)"
                R"({"text":" a","offsets":{"from":1000,"to":1200},"t_dtw":100},)"
                R"({"text":" Jack","offsets":{"from":1200,"to":1300},"t_dtw":120},)"
                R"({"text":" little","offsets":{"from":1300,"to":1600},"t_dtw":130},)"
                R"({"text":" tune","offsets":{"from":1600,"to":2000},"t_dtw":160},)"
                R"({"text":" Jack","offsets":{"from":2100,"to":2400},"t_dtw":210}]}]})";
        std::cerr << "whisper_print_progress_callback: progress = 100%" << std::endl;
        return 0;
    }
    json << R"({"transcription":[{"tokens":[)"
            R"({"text":" a","offsets":{"from":1000,"to":1200},"t_dtw":100},)"
            R"({"text":" little","offsets":{"from":1200,"to":1600},"t_dtw":120},)"
            R"({"text":" tune","offsets":{"from":1600,"to":2000},"t_dtw":160}]}]})";
    std::cerr << "whisper_print_progress_callback: progress = 100%" << std::endl;
    return 0;
}
