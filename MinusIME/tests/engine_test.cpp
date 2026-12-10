#include "engine.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

bool contains(const std::vector<ime::Candidate>& candidates, std::wstring_view word) {
    return std::ranges::any_of(candidates, [word](const auto& entry) { return entry.text == word; });
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    try {
        namespace fs = std::filesystem;
        const fs::path data = argv[1];
        const auto pinyin = ime::Dictionary::load(data / L"pinyin.v1.dict", ime::Scheme::Pinyin);
        const auto wubi = ime::Dictionary::load(data / L"wubi.v1.dict", ime::Scheme::Wubi);
        require(pinyin && wubi, "licensed dictionaries load");
        require(contains(pinyin->decode("nihao"), L"你好"), "pinyin word");
        require(contains(pinyin->decode("jintian"), L"今天"), "pinyin context");
        for (const char* code : {"pinyins", "pinyinsh"}) {
            const auto candidates = pinyin->decode(code);
            require(!candidates.empty() && candidates.front().text.starts_with(L"拼音"), code);
            require(candidates.front().tokens.size() == 2 && candidates.front().tokens[0] == L"拼音",
                    "partial tail preserves the decoded word boundary");
        }
        require(contains(pinyin->decode("pinyinshu"), L"拼音书"), "fully decoded tail");
        const auto full = pinyin->decode("zhidao");
        require(!full.empty() && full.front().text == L"知道", "full pinyin stays first");
        for (const char* code : {"zhdao", "zhida", "zhid", "zhd", "zhido"}) {
            auto candidates = pinyin->decode(code);
            candidates.resize(std::min(candidates.size(), ime::pageSize));
            require(contains(candidates, L"知道"), code);
        }
        require(!contains(pinyin->decode("zdao"), L"知道"), "keep the whole zh initial");
        require(contains(wubi->decode("wqvb"), L"你好"), "wubi word");
        require(contains(wubi->decode("wygd"), L"今天"), "wubi context");
        const auto numbers = ime::chineseNumberCandidates("010001");
        require(numbers.size() == 3 && numbers[0].text == L"零一零零零一" &&
                    numbers[1].text == L"一万零一" && numbers[2].text == L"壹万零壹",
                "Chinese numbers preserve digits and format cardinal and financial candidates");
        require(ime::chineseNumberCandidates("10")[1].text == L"十", "omit the leading one in ordinary tens");

        ime::Association starter(data / L"association.txt", {});
        starter.commit(L"今天", "jintian", {L"今天"}, false);
        require(contains(starter.predictions(), L"天气"), "static first-key prediction");
        starter.commit(L"天气", "t", {L"天气"}, true);
        require(contains(starter.predictions(), L"很好"), "trigram prediction");
        starter.commit(L"12", "", {}, false);
        require(starter.predictions().empty(), "numbers clear context");

        const fs::path scratch =
            fs::temp_directory_path() / (L"MinusIME-test-" + std::to_wstring(GetCurrentProcessId()));
        require(fs::create_directory(scratch), "unique test directory");
        const auto db = scratch / L"assoc.sqlite3";
        struct TestFiles
        {
            fs::path db;
            ~TestFiles()
            {
                std::error_code ignored;
                fs::remove_all(db.parent_path(), ignored);
            }
        } files{db};

        const auto dictionaryFile = scratch / L"weights.yaml";
        std::ofstream(dictionaryFile) << "...\n坏\tq\t12suffix\n我\tq\t30\ttr\n你\tq\n好\tq\t\n"
                                         "中\tkkkk\t10\n囧\tkkkk\t20\n𰻞\tkkkk\t30\n";
        const auto compiledFile = scratch / L"weights.dict";
        require(ime::Dictionary::compile(dictionaryFile, compiledFile, ime::Scheme::Wubi),
                "compile fixture dictionary");
        const auto mapped = ime::Dictionary::load(compiledFile, ime::Scheme::Wubi);
        require(mapped && !ime::Dictionary::load(compiledFile, ime::Scheme::Pinyin), "check the mapped scheme");
        const auto weights = mapped->decode("q");
        require(weights.size() == 3 && weights.front().text == L"我" && !contains(weights, L"坏"),
                "validate the weight field without rejecting extra columns or omitted weights");
        require(mapped->decode("kkkk").size() == 3 && mapped->decode("kkkk", ime::CharacterSet::GBK).size() == 2 &&
                    mapped->decode("kkkk", ime::CharacterSet::GB2312).front().text == L"中",
                "dictionary search respects the requested character set");
        ime::Association fourCode({}, scratch / L"wubi.sqlite3");
        fourCode.commit(L"中", "kkkk", {L"中"}, false, true);
        require(fourCode.save(), "save full-code single-character frequency");
        ime::Association reloadedFourCode({}, scratch / L"wubi.sqlite3");
        auto collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions, 1, true);
        require(collisions.front().text == L"中", "four-code frequency can promote a later-page candidate");
        collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions);
        require(collisions.front().text == L"𰻞", "turning off four-code frequency restores ordinary ranking");
        reloadedFourCode.useUserDictionary(false);
        collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions, 1, true);
        require(collisions.front().text == L"𰻞", "skipping the user dictionary disables learned reranking");
        const auto truncated = scratch / L"truncated.dict";
        fs::copy_file(compiledFile, truncated);
        fs::resize_file(truncated, fs::file_size(truncated) - 1);
        require(!ime::Dictionary::load(truncated, ime::Scheme::Wubi), "reject a truncated dictionary");
        const auto corpus = scratch / L"counts.txt";
        std::ofstream(corpus) << "-1 今天 下雨\n3 今天 天气\n10 下周 天气\n";
        ime::Association counts(corpus, {});
        counts.commit(L"今天", "jintian", {L"今天"}, false);
        require(!contains(counts.predictions(), L"下雨"), "negative frequency does not create a prediction");

        ime::Association first({}, db);
        ime::Association second({}, db);
        require(first.predictions().empty(), "cold start without corpus");
        for (auto* session : {&first, &second})
        {
            session->commit(L"今天", "jintian", {L"今天"}, false);
            session->commit(L"天气", "tianqi", {L"天气"}, false);
            session->resetContext();
        }
        first.commit(L"今天天气", "jintiantianqi", {L"今天", L"天气"}, false);
        require(fs::create_directory(db), "block database creation");
        require(!first.save() && fs::remove(db), "failed save leaves the batch available to retry");
        require(first.save() && second.save(), "atomic merge of two sessions");
        ime::Association loaded({}, db);
        loaded.commit(L"今天", "jintian", {L"今天"}, false);
        require(contains(loaded.predictions(), L"天气"), "three learned transitions survive reload");
        loaded.useUserDictionary(false);
        require(loaded.predictions().empty(), "skipping the user dictionary drops cached learned predictions");
        loaded.useUserDictionary(true);
        require(contains(loaded.predictions(), L"天气"),
                "re-enabling the user dictionary restores learned predictions");
        loaded.commit(L"你好", "hello", {L"你好"}, true);
        loaded.resetContext();

        std::vector<ime::Candidate> items{{L"天启", 1.1, false, {}}, {L"天气", 1, false, {}}, {L"你好", 0.9, false, {}},
                                          {L"甲", 0.8, false, {}},   {L"乙", 0.7, false, {}}, {L"丙", 0.6, false, {}},
                                          {L"丁", 100, false, {}}};
        loaded.rerank("tianqi", items);
        require(items.size() == 7 && items.front().text == L"天气" && items.back().text == L"丁",
                "typing memory reranks first page without changing membership");
        items = {{L"你们", 1.1, false, {}}, {L"你好", 1.0, false, {}}};
        loaded.rerank("hello", items);
        require(items.front().text == L"你们", "prediction selection does not learn typed code");
        loaded.commit(L"今天", "jintian", {L"今天"}, false);
        loaded.commit(L"你好", "nihao", {}, false);
        require(loaded.predictions().empty(), "missing tokens clear context");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
