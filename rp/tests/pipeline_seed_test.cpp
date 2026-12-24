// The games' pipeline seeds (pipeline_seeds.cpp): the text form decoded to pipelines.keys' bytes,
// a damaged or mistyped one refused, and every game's seed as the build embedded it whole.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "game.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++g_failures;
}

uint64_t fnv64(const std::vector<uint8_t>& bytes) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ull;
    return h;
}

void put_word(std::vector<uint8_t>& out, uint32_t w) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(w >> (8 * i)));
}

// A seed of 2-byte keys and 6 words: the ubershader's pipeline for key 0102, then key 0a0b
// specialised with the words 0 5 7 8 7 8 written as given (the count and checksum given, or right).
std::string sample(const char* words, const char* count = "2", const char* sum = nullptr) {
    std::vector<uint8_t> body = {0, 0x01, 0x02, 1, 0x0a, 0x0b};
    for (const uint32_t w : {0u, 5u, 7u, 8u, 7u, 8u}) put_word(body, w);
    char head[96];
    std::snprintf(head, sizeof head, "POPKEYS1 2 6 %s %016llx\n", count, static_cast<unsigned long long>(fnv64(body)));
    std::string text = "# a comment\n\n";
    text += sum ? std::string("POPKEYS1 2 6 ") + count + " " + sum + "\n" : head;
    text += "u 0102\ns 0a0b " + std::string(words) + "\n";
    return text;
}
}  // namespace

int main() {
    std::string error;
    const std::vector<uint8_t> bytes = rp::decode_pipeline_seed(sample("0 5 7,8*2"), &error);
    std::vector<uint8_t> want = {'P', 'O', 'P', 'K', 'E', 'Y', 'S', '1'};
    put_word(want, 2), put_word(want, 6);
    want.insert(want.end(), {0, 0x01, 0x02, 1, 0x0a, 0x0b});
    for (const uint32_t w : {0u, 5u, 7u, 8u, 7u, 8u}) put_word(want, w);
    check(bytes == want, "a seed's text decodes to pipelines.keys' header and records");
    if (bytes != want) std::printf("  (%s)\n", error.c_str());
    check(rp::decode_pipeline_seed(sample("0*1 5 7 8 7 8"), &error) == want, "words written out one by one decode the same");
    std::string crlf;
    for (const char c : sample("0 5 7,8*2")) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
    check(rp::decode_pipeline_seed(crlf, &error) == want, "a checkout with CR LF decodes the same");

    auto refused = [&](const std::string& text) {
        error.clear();
        return rp::decode_pipeline_seed(text, &error).empty() && !error.empty();
    };
    check(refused(sample("0 5 7,8*2", "3")), "a count that isn't the first line's is refused");
    check(refused(sample("0 5 7,8*2", "2", "0123456789abcdef")), "a checksum that isn't the first line's is refused");
    check(refused(sample("0 5 7,9*2")), "a changed word fails the checksum");
    check(refused(sample("0 5 7,8")), "too few words are refused");
    check(refused(sample("0 5 7,8*3")), "too many words are refused");
    check(refused(sample("0 5 7,8,9 7")), "a group of three is refused");
    check(refused(sample("0 5 7,8*0")), "a repeat of none is refused");
    check(refused(sample("0 5 123456789 8 7 8")), "a word over 32 bits is refused");
    check(refused(sample("0 5 7,8*2") + "x 0102\n"), "a line of no known kind is refused");
    check(refused("u 0102\n"), "a seed without its first line is refused");
    check(refused(sample("0 5 7,8*2").substr(0, sample("0 5 7,8*2").size() - 6)), "a cut-off seed is refused");

    // Every game's seed as built in: whole, and of the renderer's layout (12-byte keys, 70 words).
    const struct {
        rp::Family family;
        const char* name;
    } games[] = {{rp::Family::wii_sports, "Wii Sports"}, {rp::Family::wii_play, "Wii Play"}, {rp::Family::wii_sports_resort, "Wii Sports Resort"}};
    for (const auto& g : games) {
        const std::span<const uint8_t> seed = rp::pipeline_seed(g.family);
        uint32_t key = 0, words = 0;
        if (seed.size() >= 16) std::memcpy(&key, seed.data() + 8, 4), std::memcpy(&words, seed.data() + 12, 4);
        const bool whole = seed.size() > 16 && std::memcmp(seed.data(), "POPKEYS1", 8) == 0 && key == 12 && words == 70;
        const std::string what = std::string(g.name) + "'s seed is built in whole, 12-byte keys and 70 words";
        check(whole, what.c_str());
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
