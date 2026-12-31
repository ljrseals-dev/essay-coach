// EssayBot: offline essay coach with optional LLM API and local HTTP API (POSIX, C++23)
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <expected>
#include <format>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using std::string, std::string_view;

struct Style { string_view key, name, what, prompt, questions; };
constexpr std::array<Style, 5> styles{{
 {"hermit","Hermit Crab Essay","Borrows the shell of a non-essay form (recipe, list, questionnaire) for personal reflection.",
  "Write a packing list for a move you did not want to make.",
  "Which form fits your material, and which of its rules will your story strain against?"},
 {"braided","Braided Essay","Weaves two or more threads so they illuminate each other.",
  "Braid a family recipe, a fact about tides, and one argument you remember.",
  "What are your two or three threads, and what image could appear in each?"},
 {"defamiliar","Defamiliarization Essay","Makes the familiar strange to force fresh perception.",
  "Describe brushing your teeth as a ritual seen by a visitor.",
  "Which routine thing will you stop naming, and what do your senses report first?"},
 {"segmented","Segmented Essay","Breaks text into sections; meaning arises through juxtaposition.",
  "Five numbered moments about one question you never answered.",
  "Which two moments change each other when placed side by side?"},
 {"humor","Humorous Essay","Uses wit, irony and comic timing to explore a personal theme.",
  "Defend your worst habit as a serious scholar would.",
  "What is the sincere point under the joke, and what exact detail makes it funny?"},
}};

string lower(string_view s) {
    string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

string offline_reply(string_view input) {
    const string q = lower(input);
    std::vector<const Style*> hits;
    for (const auto& s : styles) if (q.contains(s.key)) hits.push_back(&s);
    string out;
    for (const Style* s : hits) {
        out += std::format("{}: {}\n", s->name, s->what);
        if (q.contains("questions") || q.contains("how")) out += std::format("{}\n", s->questions);
        else out += std::format("Try: {}\n", s->prompt);
    }
    if (!out.empty()) return out;
    if (q.contains("prompt")) {
        for (const auto& s : styles) out += std::format("{}: {}\n", s.name, s.prompt);
        return out;
    }
    out = "Offline coach. Name a style, adding 'questions' for steps, or ask for 'prompts'.\n";
    for (const auto& s : styles) out += std::format("- {} ({})\n", s.name, s.key);
    return out;
}

// Quoted-string escaping shared by JSON and curl config files.
string escape(string_view s, bool json) {
    string out;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) { if (json) out += std::format("\\u{:04x}", unsigned{c}); }
        else out += static_cast<char>(c);
    }
    return out;
}

void put_utf8(string& o, unsigned cp) {
    auto add = [&](unsigned v) { o += static_cast<char>(v); };
    if (cp < 0x80) add(cp);
    else if (cp < 0x800) { add(0xC0 | cp >> 6); add(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { add(0xE0 | cp >> 12); add(0x80 | (cp >> 6 & 63)); add(0x80 | (cp & 63)); }
    else { add(0xF0 | cp >> 18); add(0x80 | (cp >> 12 & 63)); add(0x80 | (cp >> 6 & 63)); add(0x80 | (cp & 63)); }
}

// Returns the first string value of "content" in a chat completion response.
std::expected<string, string> extract_content(string_view j) {
    size_t p = 0;
    while ((p = j.find("\"content\"", p)) != j.npos) {
        p += 9;
        size_t i = j.find_first_not_of(" \t\r\n", p);
        if (i == j.npos || j[i] != ':') continue;
        i = j.find_first_not_of(" \t\r\n", i + 1);
        if (i == j.npos || j[i] != '"') continue;
        auto hex = [&](size_t at) -> unsigned {
            if (at + 4 > j.size()) return 0xFFFD;
            return static_cast<unsigned>(std::strtoul(string(j.substr(at, 4)).c_str(), nullptr, 16));
        };
        string out;
        for (++i; i < j.size(); ++i) {
            char c = j[i];
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            if (++i >= j.size()) break;
            switch (j[i]) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': case 'b': case 'f': break;
                case 'u': {
                    unsigned cp = hex(i + 1); i += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 2 < j.size() && j[i+1] == '\\' && j[i+2] == 'u') {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (hex(i + 3) - 0xDC00); i += 6;
                    }
                    put_utf8(out, cp); break;
                }
                default: out += j[i];
            }
        }
        break;
    }
    return std::unexpected("no reply text in API response");
}

struct Msg { string role, text; };

string env(const char* name) { const char* v = std::getenv(name); return v ? v : ""; }

// Runs curl with its whole config on stdin, so the API key never appears in the process list.
std::expected<string, string> api_reply(const std::vector<Msg>& history) {
    const string url = env("ESSAYBOT_URL"), key = env("ESSAYBOT_KEY"), model = env("ESSAYBOT_MODEL");
    const string path = env("ESSAYBOT_PROMPT").empty() ? "prompts/system.txt" : env("ESSAYBOT_PROMPT");
    std::ifstream file(path);
    const string system{std::istreambuf_iterator<char>(file), {}};
    if (system.empty()) return std::unexpected("cannot read " + path);
    string body = std::format("{{\"model\":\"{}\",\"messages\":[{{\"role\":\"system\",\"content\":"
        "\"{}\"}}",
        escape(model, true), escape(system, true));
    for (const auto& m : history)
        body += std::format(",{{\"role\":\"{}\",\"content\":\"{}\"}}", m.role, escape(m.text, true));
    body += "]}";
    string cfg = std::format("url = \"{}\"\nheader = \"Content-Type: application/json\"\ndata-raw = \"{}\"\n",
                             escape(url, false), escape(body, false));
    if (!key.empty()) cfg += std::format("header = \"Authorization: Bearer {}\"\n", escape(key, false));

    int in[2], out[2];
    if (pipe(in) || pipe(out)) return std::unexpected("pipe failed");
    const pid_t pid = fork();
    if (pid < 0) return std::unexpected("fork failed");
    if (pid == 0) {
        dup2(in[0], 0); dup2(out[1], 1);
        for (int fd : {in[0], in[1], out[0], out[1]}) close(fd);
        execlp("curl", "curl", "-q", "-sS", "--fail", "--max-time", "900", "-K", "-", nullptr);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    for (size_t sent = 0; sent < cfg.size();) {
        const ssize_t n = write(in[1], cfg.data() + sent, cfg.size() - sent);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
    close(in[1]);
    string resp; char buf[4096];
    for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) resp.append(buf, static_cast<size_t>(n));
    close(out[0]);
    int status = 0; waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::unexpected("API request failed");
    auto reply = extract_content(resp);
    if (reply) {  // some local models inline their reasoning
        if (auto end = reply->find("</think>"); end != string::npos) reply->erase(0, end + 8);
    }
    return reply;
}

bool legal() { return env("ESSAYBOT_PROMPT").contains("legal"); }

string fallback(const string& input) {
    return legal() ? "Legal scholar mode needs a model. Start it with run.sh or set ESSAYBOT_URL." : offline_reply(input);
}

string respond(std::vector<Msg>& history, const string& input) {
    history.push_back({"user", input});
    string reply;
    if (!env("ESSAYBOT_URL").empty()) {
        if (auto r = api_reply(history)) reply = *r;
        else reply = std::format("[{}; no model reply]\n{}", r.error(), fallback(input));
    } else reply = fallback(input);
    history.push_back({"assistant", reply});
    if (history.size() > 12) history.erase(history.begin(), history.begin() + 2);
    return reply;
}

void handle(int fd) {
    timeval tv{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    string req; char buf[4096];
    size_t head = string::npos, len = 0;
    while (req.size() < 65536) {
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
        if (head == string::npos && (head = req.find("\r\n\r\n")) != string::npos) {
            const string h = lower(req.substr(0, head));
            if (auto p = h.find("content-length:"); p != h.npos) len = std::strtoul(h.c_str() + p + 15, nullptr, 10);
        }
        if (head != string::npos && (len > 32768 || req.size() >= head + 4 + len)) break;
    }
    string status = "200 OK", json;
    const string h = head == string::npos ? "" : lower(req.substr(0, head));
    // Browsers send Origin: refusing it stops web pages from spending your API key.
    if (h.contains("\r\norigin:")) { status = "403 Forbidden"; json = R"({"error":"browser requests refused"})"; }
    else if (h.starts_with("get /health ")) json = R"({"status":"ok"})";
    else if (h.starts_with("post /chat ") && len > 0 && len <= 32768 && req.size() >= head + 4 + len) {
        std::vector<Msg> history;
        json = std::format("{{\"reply\":\"{}\"}}", escape(respond(history, req.substr(head + 4, len)), true));
    } else { status = "400 Bad Request"; json = R"({"error":"use GET /health or POST /chat with a text body"})"; }
    const string res = std::format("HTTP/1.1 {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n"
                                   "Connection: close\r\n\r\n{}", status, json.size(), json);
    send(fd, res.data(), res.size(), 0);
}

int serve(int port) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    const int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(s, 8)) {
        std::cerr << "cannot listen on port " << port << '\n';
        return 1;
    }
    std::cout << "API on http://127.0.0.1:" << port << std::endl;
    for (;;) {  // one request at a time
        const int c = accept(s, nullptr, nullptr);
        if (c < 0) continue;
        handle(c);
        close(c);
    }
}

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    if (argc > 1 && string_view(argv[1]) == "--serve") {
        const int port = argc > 2 ? std::atoi(argv[2]) : 8080;
        if (port < 1 || port > 65535) { std::cerr << "bad port\n"; return 1; }
        return serve(port);
    }
    if (!legal()) std::cout << "EssayBot: free write, a specific form, draft review or brainstorming?\n"
                 "(/draft to paste several lines, quit to exit)\n";
    if (legal()) std::cout << "Legal scholar mode (not legal advice). What is your question and jurisdiction?\n";
    std::vector<Msg> history;
    for (string line; std::cout << "> " && std::getline(std::cin, line) && line != "quit";) {
        if (line == "/draft") {  // multi-line paste, finished by /end
            std::cout << "Paste your draft, then /end on its own line.\n";
            line.clear();
            for (string part; std::getline(std::cin, part) && part != "/end";) line += part + '\n';
        }
        if (!line.empty()) std::cout << respond(history, line) << '\n';
    }
}
