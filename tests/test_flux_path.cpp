// Host test for the Flux request path of mod_deepgram_transcribe.
#include <map>
#include <string>
#include <vector>

#include "flux_path.hpp"
#include "test_util.h"

using namespace deepgram;

static std::string build(const char* model, const std::map<std::string, std::string>& vars) {
  return constructFluxPath(model, 8000, [&vars](const char* name) -> const char* {
    auto it = vars.find(name);
    return it == vars.end() ? nullptr : it->second.c_str();
  });
}

static std::string configError(const std::map<std::string, std::string>& vars, int channels = 1) {
  return fluxConfigError(channels, [&vars](const char* name) -> const char* {
    auto it = vars.find(name);
    return it == vars.end() ? nullptr : it->second.c_str();
  });
}

static const std::string base = "/v2/listen?model=flux-general-en&encoding=linear16&sample_rate=8000";

TEST("only the flux family is served on v2") {
  CHECK(isFluxModel("flux-general-en"));
  CHECK(isFluxModel("Flux"));
  CHECK(!isFluxModel("fluxion"));
  CHECK(!isFluxModel("nova-3-general"));
  CHECK(!isFluxModel(nullptr));
}

TEST("what v2 refuses, and a switch that is off, are not sent") {
  CHECK(build("flux-general-en", {}) == base);
  CHECK(build("flux-general-en", {{"DEEPGRAM_SPEECH_ENABLE_SMART_FORMAT", "true"},
                                  {"DEEPGRAM_SPEECH_ENABLE_AUTOMATIC_PUNCTUATION", "true"},
                                  {"DEEPGRAM_SPEECH_KEYWORDS", "a"},
                                  {"DEEPGRAM_SPEECH_ENDPOINTING", "300"},
                                  {"DEEPGRAM_SPEECH_EOT_THRESHOLD", ""},
                                  {"DEEPGRAM_SPEECH_NUMERALS", "false"}}) == base);
}

TEST("every option of v2") {
  CHECK(build("flux-general-multi", {{"DEEPGRAM_SPEECH_EOT_THRESHOLD", "0.8"},
                                     {"DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", "0.4"},
                                     {"DEEPGRAM_SPEECH_EOT_TIMEOUT_MS", "5000"},
                                     {"DEEPGRAM_SPEECH_PROFANITY_FILTER", "true"},
                                     {"DEEPGRAM_SPEECH_NUMERALS", "1"},
                                     {"DEEPGRAM_SPEECH_KEYTERMS", "book a table, caf\xC3\xA9,,&x=1"},
                                     {"DEEPGRAM_SPEECH_LANGUAGE_HINTS", "en,de"},
                                     {"DEEPGRAM_SPEECH_TAG", "t"}}) ==
        "/v2/listen?model=flux-general-multi&encoding=linear16&sample_rate=8000"
        "&eot_threshold=0.8&eager_eot_threshold=0.4&eot_timeout_ms=5000&profanity_filter=true&numerals=true"
        "&keyterm=book%20a%20table&keyterm=caf%C3%A9&keyterm=%26x%3D1&language_hint=en&language_hint=de&tag=t");
}

TEST("redact is passed through, supported by v2 or not") {
  CHECK(build("flux-general-en", {{"DEEPGRAM_SPEECH_REDACT", "numbers"}}) == base + "&redact=numbers");
  CHECK(build("flux-general-en", {{"DEEPGRAM_SPEECH_REDACT", "pci"}}) == base + "&redact=pci");
}

TEST("documented ranges are inclusive and enforced") {
  struct { const char* name; std::vector<const char*> good, bad; } cases[] = {
    {"DEEPGRAM_SPEECH_EOT_THRESHOLD", {"0.5", "0.7", "1.0", "1", ""}, {"0.49", "1.01", "-1", "abc", "0.7x", "0,7", "nan"}},
    {"DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", {"0.3", "0.9"}, {"0.29", "0.91"}},
    {"DEEPGRAM_SPEECH_EOT_TIMEOUT_MS", {"500", "60000"}, {"499", "60001", "1500.5", "99999999999999"}}
  };
  CHECK(configError({}).empty());
  for (auto& c : cases) {
    for (const char* v : c.good) CHECK(configError({{c.name, v}}).empty());
    for (const char* v : c.bad) CHECK(configError({{c.name, v}}).find(c.name) == 0);
  }
}

TEST("eager threshold may equal but not exceed the end-of-turn threshold") {
  CHECK(configError({{"DEEPGRAM_SPEECH_EOT_THRESHOLD", "0.6"}, {"DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", "0.6"}}).empty());
  CHECK(!configError({{"DEEPGRAM_SPEECH_EOT_THRESHOLD", "0.6"}, {"DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", "0.61"}}).empty());
}

TEST("two channels are refused") {
  CHECK(!configError({}, 2).empty());
}

TEST("a chunk is 80ms of L16 mono") {
  CHECK_EQ(fluxChunkBytes(8000), (size_t) 1280);
}

TEST("only an empty Update is withheld from the consumer") {
  CHECK(!fluxForwardTurnInfo("Update", false));
  CHECK(fluxForwardTurnInfo("Update", true));
  for (const char* e : {"StartOfTurn", "EagerEndOfTurn", "TurnResumed", "EndOfTurn", "SomethingNew"}) {
    CHECK(fluxForwardTurnInfo(e, false));
  }
}

int main() { return tu::run(); }
