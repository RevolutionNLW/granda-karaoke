// Stands in for the Song Maker engine's two processes in tests (no AI
// models, any platform):
//   as the separator (arguments contain --mix): writes vocals.wav and
//   instrumental.wav (copies of the mix) into --out, reporting progress as
//   JSON lines;
//   as whisper.cpp (arguments contain -ojf): writes "<-of>.json" with a
//   few timed words and prints "progress = 100%" to stderr.
// FKS_FAKE_ENGINE chooses the behaviour: ok (default), error, crash, hang,
// whisper-error, whisper-hang (the last two: only the listening step),
// hallucinate (hears "Jack", a word that is not sung, in the middle and
// after the last word).
// Listening to a part (whisper.cpp without --vad: listening again, or timing
// the words of lines placed by hand) hears what FKS_FAKE_PART_WORDS says, as
// "word:fromMs:toMs,..." in the part's own time; "error" fails, "hang" never
// ends. Unset: the same words as the whole song.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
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

} // namespace

int main(int argc, char** argv)
{
    const std::vector<std::string> args(argv + 1, argv + argc);
    const char* modeValue = std::getenv("FKS_FAKE_ENGINE");
    const std::string mode = modeValue ? modeValue : "ok";
    const bool separating = !argAfter(args, "--mix").empty();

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
        if (!copyFile(mix, out + "/vocals.wav") || !copyFile(mix, out + "/instrumental.wav"))
            return 5;
        std::cout << "{\"done\": true, \"device\": \"fake\"}" << std::endl;
        return 0;
    }

    // whisper.cpp
    const bool part = std::find(args.begin(), args.end(), "--vad") == args.end();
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
