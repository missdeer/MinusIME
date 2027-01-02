#include "engine.h"
#include "composition.h"
#include "wubi.h"
#include "cell_dictionary.h"
#include "miniz.h"

#include "storage.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#include <sys/wait.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace
{

void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}

bool contains(const std::vector<ime::Candidate>& candidates, ime::TextView word)
{
    return std::ranges::any_of(candidates,
                               [word](const auto& entry)
                               {
                                   return entry.text == word;
                               });
}

struct CompositionFixture final : ime::Composition
{
    explicit CompositionFixture(ime::Scheme scheme, const std::filesystem::path& data) : Composition(scheme)
    {
        dataDirectory_ = data;
        dictionary_ =
            ime::Dictionary::load(data / (scheme == ime::Scheme::Wubi ? "wubi.v1.dict" : "pinyin.v1.dict"), scheme);
        require(bool(dictionary_), "load composition fixture");
        if (scheme == ime::Scheme::Wubi)
        {
            wubi_.emplace(*dictionary_);
        }
        else
        {
            memory.configure(settings_);
        }
    }
    ime::Association memory{{}, {}};
    ime::Text marked, committed;
    bool reject{};
    ime::Editor editor{[this](ime::TextView value)
                       {
                           if (reject)
                           {
                               return -1;
                           }
                           marked = value;
                           return 0;
                       },
                       [this](ime::TextView value)
                       {
                           if (reject)
                           {
                               return -1;
                           }
                           committed = value;
                           marked.clear();
                           clearInput();
                           return 0;
                       },
                       [this](ime::Unit value)
                       {
                           committed = value;
                           return 0;
                       },
                       []
                       {
                           return true;
                       },
                       [this]
                       {
                           memory.resetContext();
                       },
                       []
                       {
                       },
                       []
                       {
                       },
                       []
                       {
                       },
                       [](bool)
                       {
                       },
                       [this]
                       {
                           return &memory;
                       },
                       10};
    void type(std::string_view code)
    {
        for (char c : code)
        {
            require(process(editor, {c - 'a' + 'A', static_cast<ime::Unit>(c), 0, true}) == 0, "consume letter");
        }
    }
    void testPinyin()
    {
        type("ni");
        reject = true;
        require(process(editor, {'H', u'h', 0, true}) < 0 && code_ == "ni" && marked == IME_TEXT("ni"),
                "rejected preedit is transactional");
        reject = false;
        type("hao");
        reject = true;
        require(process(editor, {ime::KeyEvent::space}) < 0 && code_ == "nihao" && !normal_.empty(),
                "failed commit retains candidates");
        reject = false;
        require(process(editor, {ime::KeyEvent::space}) == 0 && committed == IME_TEXT("你好") && marked.empty(),
                "retry commit");
        type("ni");
        require(process(editor, {ime::KeyEvent::tab}) == 0 && auxReady_, "Tab arms auxiliary");
        type("ps");
        require(contains(normal_, IME_TEXT("你")), "shared stroke filtering");
        require(process(editor, {ime::KeyEvent::escape}) == 0 && marked.empty(), "cancel marked text");
        type("pinyinjianjian");
        const auto first = std::ranges::find_if(normal_,
                                                [](const auto& item)
                                                {
                                                    return item.text == IME_TEXT("拼音") && !item.spelling.empty();
                                                });
        require(first != normal_.end() && choose(editor, *first) == 0 && marked == IME_TEXT("拼音jianjian"),
                "select pinyin segment");
        require(process(editor, {ime::KeyEvent::back}) == 0 && marked == IME_TEXT("pinyinjianjian"), "undo segment");
    }
    void testWubi()
    {
        settings_.candidatesPerPage = 4;
        configure(&memory);
        require(candidatesPerPage() == 4 && subsequentCapacity() == 4, "Wubi uses one capacity on all pages");
        type("gg");
        const auto rows = pageRows();
        require(rows[0] && candidateTitle(false) == IME_TEXT("gg"), "candidate header without page counter");
        const auto parts = candidateParts(0, *rows[0]);
        require(parts.sequence == IME_TEXT("1.") && parts.word == rows[0]->text && parts.hint.empty() &&
                    candidateLabel(0, *rows[0]) == IME_TEXT("1. ") + parts.word,
                "separate number and word for skin colors");
        require(process(editor, {ime::KeyEvent::escape}) == 0, "cancel gg");
        type("wqvba");
        require(committed == IME_TEXT("你好") && marked == IME_TEXT("a"),
                "fifth key commits and starts next composition");
    }
};

void testMappedAssociation(const std::filesystem::path& scratch)
{
    const auto corpus = scratch / IME_TEXT("fixture.txt");
    const auto model = scratch / IME_TEXT("fixture.bin");
    std::ofstream(corpus) << "5 你好 世界\n";
    const uint32_t header[]{4, 3, 4, 1000};
    const struct
    {
        ime::Unit word[8];
        uint32_t count;
    } words[]{{IME_TEXT("北京"), 100}, {IME_TEXT("大学"), 100}, {IME_TEXT("学生"), 20}, {IME_TEXT("的"), 300}};
    const uint32_t rows[][4]{{0, 1, 0, 100}, {0, 2, 1, 100}, {1, 2, 3, 8}};
    const uint32_t edges[][2]{{2, 50}, {3, 9}, {4, 11}, {3, 7}};
    {
        std::ofstream out(model, std::ios::binary);
        out.write("MIMENG01", 8);
        out.write(reinterpret_cast<const char*>(header), sizeof(header));
        out.write(reinterpret_cast<const char*>(words), sizeof(words));
        out.write(reinterpret_cast<const char*>(rows), sizeof(rows));
        out.write(reinterpret_cast<const char*>(edges), sizeof(edges));
    }
    ime::Association active(corpus, {});
    {
        ime::Association table(corpus, {});
        table.commit(IME_TEXT("大学"), "daxue", {IME_TEXT("大学")}, false);
        require(table.predictions().empty(), "retain unpruned totals and filter high background frequency");
        std::vector<ime::Candidate> choices{{IME_TEXT("学校"), 1.1}, {IME_TEXT("学生"), 1.0}};
        table.rerank("xue", choices);
        require(choices.front().text == IME_TEXT("学生"), "mapped pairs also rerank ordinary candidates");
        table.resetContext();
        table.commit(IME_TEXT("北京"), "beijing", {IME_TEXT("北京")}, false);
        require(contains(table.predictions(), IME_TEXT("大学")), "mapped bigram");
        table.commit(IME_TEXT("大学"), "daxue", {IME_TEXT("大学")}, false);
        require(contains(table.predictions(), IME_TEXT("学生")), "last mapped trigram row");
    }
    const auto old = scratch / IME_TEXT("previous.bin");
    std::filesystem::rename(model, old);
    std::filesystem::copy_file(old, model);
    {
        std::fstream file(model, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(8 + sizeof(header));
        file.write(reinterpret_cast<const char*>(IME_TEXT("")), sizeof(ime::Unit));
        file.close();
        require(file.good(), "clear the first vocabulary entry");
        ime::Association malformed(corpus, {});
        malformed.commit(IME_TEXT("你好。"), "", {}, false);
        require(malformed.predictions().empty(), "punctuation cannot match an empty vocabulary entry");
        malformed.commit(IME_TEXT("大学"), "", {IME_TEXT("大学")}, false);
        std::vector<ime::Candidate> choices{{IME_TEXT("学校"), 1.1}, {IME_TEXT("学生"), 1.0}};
        malformed.rerank("xue", choices);
        require(choices.front().text == IME_TEXT("学校"), "reject the whole model when the first word is empty");
    }
    std::filesystem::copy_file(old, model, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::resize_file(model, std::filesystem::file_size(model) - 1);
    ime::Association fallback(corpus, {});
    active.commit(IME_TEXT("北京"), "", {IME_TEXT("北京")}, false);
    require(contains(active.predictions(), IME_TEXT("大学")), "existing sessions retain the previous mapping");
    fallback.commit(IME_TEXT("北京"), "", {IME_TEXT("北京")}, false);
    require(fallback.predictions().empty(), "reject a truncated n-gram table");
    fallback.commit(IME_TEXT("你好"), "", {IME_TEXT("你好")}, false);
    require(contains(fallback.predictions(), IME_TEXT("世界")), "keep text predictions when the model is damaged");
}

void testPinyinOptions(const ime::Dictionary& dictionary)
{
    ime::InputSettings options;
    const auto lookup = [&](std::string_view code)
    {
        return dictionary.decode(code, options.charset, options);
    };
    options.shortInitials = 1;
    require(contains(lookup("zdao"), IME_TEXT("知道")), "allow a short retroflex initial");
    options.shortInitials = 0;
    options.fuzzy[0] = options.fuzzy[3] = true;
    require(contains(lookup("zhou"), IME_TEXT("走")) && contains(lookup("zou"), IME_TEXT("周")),
            "match zh and z in both directions");
    require(contains(lookup("lihao"), IME_TEXT("你好")), "match a fuzzy initial in a phrase");
    options.fuzzy.fill(false);
    options.fuzzy[6] = true;
    require(contains(lookup("changang"), IME_TEXT("长安")), "match the final of the second syllable");
    options.fuzzy.fill(false);
    options.autoSplit = false;
    require(!contains(lookup("xian"), IME_TEXT("西安")) && contains(lookup("xi'an"), IME_TEXT("西安")),
            "require an explicit separator before an");
    options.autoSplit = true;
    const auto repeated = lookup("pinyinjianjian");
    require(!repeated.empty() && repeated.front().text == IME_TEXT("拼音渐渐") &&
                contains(repeated, IME_TEXT("拼音减减")),
            "offer a doubled final character alongside the automatic sentence");
    const auto separated = lookup("pin'yin'jian'jian");
    const auto prefix = std::ranges::find(separated, IME_TEXT("拼音"), &ime::Candidate::text);
    require(prefix != separated.end() && prefix->spelling == "pin'yin'", "consume explicit separators with the prefix");
    require(contains(lookup("jianjian"), IME_TEXT("减")) && !contains(lookup("jian"), IME_TEXT("家")),
            "split an exact phrase but keep a single syllable intact");
    options.compose = false;
    require(!contains(lookup("jianjian"), IME_TEXT("减")), "disable prefix choices with composition");
    require(!contains(lookup("pinyinshu"), IME_TEXT("拼音书")), "disable composition of a segmented sentence");
    options.incomplete = false;
    require(!contains(lookup("zhd"), IME_TEXT("知道")) && contains(lookup("zhidao"), IME_TEXT("知道")),
            "require complete spelling");

    ime::Association memory({}, {});
    options.undoWord = true;
    memory.configure(options);
    memory.commit(IME_TEXT("知道"), "zhidao", {IME_TEXT("知道")}, false);
    auto candidates = std::vector<ime::Candidate>{{IME_TEXT("指导"), 100}, {IME_TEXT("知道"), 1}};
    memory.rerank("zhidao", candidates);
    require(candidates.front().text == IME_TEXT("知道"), "pin the selected phrase");
    memory.undoNewWord();
    memory.rerank("zhidao", candidates);
    require(candidates.front().text == IME_TEXT("指导"), "undo learning a new phrase");
}

void testExtractedDictionary(const std::filesystem::path& scratch)
{
    using ime::Dictionary;
    using ime::Scheme;
    const auto source = scratch / IME_TEXT("extracted.txt");
    const auto output = scratch / IME_TEXT("extracted.v1.dict");
    std::ofstream(source) << "# word\tcode\tpriority\n"
                             "绿A\tlü A\t700\tword\n"
                             "驴A\tlü A\t200\tword\n"
                             "吕A\tlü A\t\tword\n"
                             "绿1\tlü 1\t100\tword\n"
                             "策略\tce lüe\t300\n虐待\tnue dai\t400\n"
                             "卤鹅\tlu e\t500\n女儿\tnv er\t600\n";
    require(Dictionary::compile(source, output, Scheme::Pinyin, Dictionary::SourceFormat::PriorityTsv),
            "compile an extracted TSV without a YAML header");
    const auto dictionary = Dictionary::load(output, Scheme::Pinyin);
    require(dictionary != nullptr, "load the compiled extracted dictionary");
    const auto candidates = dictionary->decode("lva");
    require(candidates.size() == 3 && candidates[0].text == IME_TEXT("驴A") && candidates[1].text == IME_TEXT("绿A") &&
                candidates[2].text == IME_TEXT("吕A") && dictionary->decode("lv1").empty(),
            "normalize pinyin, prefer smaller priority scores, and skip digit codes");

    ime::InputSettings exact;
    exact.compose = exact.incomplete = false;
    const auto lookup = [&](const char* code)
    {
        return dictionary->decode(code, exact.charset, exact);
    };
    const auto original = lookup("celve");
    const auto alternate = lookup("celue");
    require(original.size() == 1 && alternate.size() == 1 && alternate.front().text == IME_TEXT("策略") &&
                alternate.front().score == original.front().score && contains(lookup("nvedai"), IME_TEXT("虐待")),
            "accept both spellings with unchanged scores");
    require(contains(lookup("lu'e"), IME_TEXT("卤鹅")) && lookup("lve").empty() &&
                contains(lookup("nv'er"), IME_TEXT("女儿")) && lookup("nuer").empty(),
            "keep separate syllables distinct");

    const auto merged = scratch / IME_TEXT("spellings.v1.dict");
    require(Dictionary::merge(output, merged, Scheme::Pinyin, {{"lue lve", IME_TEXT("略略")}}),
            "merge alternate spellings");
    const auto imported = Dictionary::load(merged, Scheme::Pinyin);
    for (const char* code : {"luelue", "luelve", "lvelue", "lvelve"})
    {
        require(imported && contains(imported->decode(code, exact.charset, exact), IME_TEXT("略略")), code);
    }
}

void testBaiduPinyin(const std::filesystem::path& data)
{
    const auto dictionary = ime::Dictionary::load(data / IME_TEXT("baidu_pinyin.v1.dict"), ime::Scheme::Pinyin);
    require(dictionary != nullptr, "load Baidu Pinyin dictionary");
    const auto first = [&](const char* code, ime::TextView expected)
    {
        const auto candidates = dictionary->decode(code);
        require(!candidates.empty() && candidates.front().text == expected, code);
    };
    first("wo", IME_TEXT("我"));
    first("shi", IME_TEXT("是"));
    first("hang", IME_TEXT("行"));
    first("xing", IME_TEXT("行"));
    first("nv", IME_TEXT("女"));
    first("nihao", IME_TEXT("你好"));
}

void testWubiSettings(const std::filesystem::path& scratch)
{
    using namespace ime;
    const auto source = scratch / IME_TEXT("table.yaml");
    const auto file = scratch / IME_TEXT("table.dict");
    const auto edits = scratch / IME_TEXT("table.edits");
    const auto list = scratch / IME_TEXT("table.txt");
    std::ofstream(source) << "...\n我\tq\t20\n我\ttrnt\t20\n你\ttrnt\t10\n你好\ttrnt\t15\n。\tzzbd\t5\n"
                             "工\taa\t1\n式\taaaa\t8\n苷\taaaa\t5\n";
    require(Dictionary::compile(source, file, Scheme::Wubi), "compile Wubi settings fixture");
    const auto dict = Dictionary::load(file, Scheme::Wubi);
    require(dict != nullptr, "load Wubi settings fixture");
    WubiTable table(*dict, edits);
    InputSettings s;
    s.incomplete = false;
    s.highlightShort = true;
    s.triple = true;
    require(table.decode("aa", s.charset, s).size() == 3, "generate three two-key characters without prefix hints");
    auto items = table.decode("trnt", s.charset, s);
    require(items.size() == 3 && items[0].shortCode == "q", "find shorter Wubi spellings");
    s.demoteShort = true;
    table.arrange("trnt", items, s);
    require(items.back().text == IME_TEXT("我"), "demote characters with a shorter spelling");
    s.demoteShort = false;
    s.order = 1;
    table.arrange("trnt", items, s);
    require(items.back().text == IME_TEXT("你好"), "prefer single characters");
    s.order = 3;
    table.arrange("trnt", items, s);
    require(items.front().text == IME_TEXT("你好"), "prefer phrases");
    s.order = 0;
    s.incomplete = true;
    s.fullPhrases = true;
    require(!contains(table.decode("tr", s.charset, s), IME_TEXT("你好")), "suppress incomplete phrases");
    s.phrases = false;
    s.symbols = false;
    require(table.decode("trnt", s.charset, s).size() == 2 && table.decode("zzbd", s.charset, s).empty(),
            "search filters");
    s.phrases = s.symbols = true;
    std::ofstream(list) << "好\taa\n";
    require(table.importList(WubiList::Triple, list) && table.decode("aa", s.charset, s).front().text == IME_TEXT("好"),
            "apply custom triple");
    std::ofstream(list) << "你\n";
    require(table.importList(WubiList::Common, list) && table.decode("trnt", CharacterSet::Common, s).size() == 2,
            "custom character set");
    std::ofstream(list) << "自造\ttrnt\n";
    s.customFirst = true;
    require(table.importList(WubiList::Words, list) &&
                table.decode("trnt", s.charset, s).front().text == IME_TEXT("自造"),
            "custom words first");
    std::ofstream(list) << "失败\ttrnt\n错行\n";
    WubiTable other(*dict, scratch / IME_TEXT("other.edits"));
    require(!table.importList(WubiList::Words, list) && table.stats(s.charset).phrases == 2 &&
                other.stats(s.charset).phrases == 1,
            "transactional import and independent dictionaries");
    const auto backup = scratch / IME_TEXT("backup.txt");
    require(table.exportList(WubiList::Words, backup) && !table.exportList(WubiList::Words, backup),
            "export without overwriting files");
    require(table.remove(false) && table.stats(s.charset).phrases == 0 && table.remove(true) &&
                table.decode("zzbd", s.charset, s).empty(),
            "remove phrases and symbols independently");
    require(table.restore() && table.stats(s.charset).phrases == 1 && !table.decode("zzbd", s.charset, s).empty(),
            "recover built-in entries");
    require(table.importList(WubiList::Words, backup) && table.stats(s.charset).phrases == 2,
            "restore exported edits without duplicates");
    s.customFirst = false;
    items = table.decode("trnt", s.charset, s);
    require(table.promote("trnt", items, 2, true), "move one place");
    WubiTable again(*dict, edits);
    again.arrange("trnt", items, s);
    require(items[1].text == IME_TEXT("你"), "manual priority survives a reload");

    std::ofstream(list) << "U盘\tuute\n3D打印\tdyyy\nnm\tzzdw\n";
    require(other.importList(WubiList::Words, list) && other.stats(s.charset).phrases == 3,
            "count mixed Chinese phrases but exclude the unit symbol");
    require(other.remove(true) && other.decode("zzdw", s.charset, s).empty() &&
                contains(other.decode("uute", s.charset, s), IME_TEXT("U盘")) &&
                contains(other.decode("dyyy", s.charset, s), IME_TEXT("3D打印")),
            "deleting symbols preserves mixed Chinese phrases");
    require(other.remove(false) && other.decode("uute", s.charset, s).empty(),
            "deleting phrases removes mixed Chinese entries");

    const auto extra = scratch / IME_TEXT("extra.dict");
    std::ofstream(list) << "你\tni\t100\n你\talternate\t300\n我\two\t1\n我你\two ni\t50\n你我\tni wo\t60\n";
    require(Dictionary::compileWubiExtension(list, source, extra), "compile Wanxiang readings against full codes");
    const auto extension = Dictionary::load(extra, Scheme::Wubi);
    require(extension != nullptr, "load compiled extension");
    const auto singles = extension->decode("trnt");
    require(singles.size() == 2 && singles.front().text == IME_TEXT("你") &&
                std::abs(singles.front().score - (1.0 + std::log1p(400))) < 1e-10,
            "sum weights before log scoring");
    WubiTable combined(*dict, scratch / IME_TEXT("combined.edits"));
    InputSettings settings;
    const auto lookup = [&](std::string_view code)
    {
        return combined.decode(code, {}, settings, extension.get());
    };
    require(lookup("trtr").empty(), "extension defaults off");
    settings.wanxiangExtension = true;
    require(!contains(lookup("t"), IME_TEXT("你我")) && !contains(lookup("tr"), IME_TEXT("你我")) &&
                lookup("trt").empty(),
            "prefix hints never query the extension");
    auto added = lookup("trtr");
    require(added.size() == 2 && added.front().text == IME_TEXT("你我") && added.front().extension,
            "rank extension words by frequency at four keys");
    require(combined.promote("trtr", added, 1, false), "manually promote an extension candidate");
    combined.arrange("trtr", added, settings);
    require(added.front().text == IME_TEXT("我你"), "manual order applies to extension words");
    settings.phrases = false;
    require(lookup("trtr").empty(), "respect phrase filtering in extension");
    settings.phrases = true;
    const auto duplicates = lookup("trnt");
    require(duplicates.size() == 3 && duplicates.front().text == IME_TEXT("我") && !duplicates.back().extension,
            "base weights win for duplicates");
}

void testWubiExtension(const std::filesystem::path& data)
{
    using namespace ime;
    using Source = BaseDictionarySource;
    InputSettings options;
    options.wanxiangExtension = true;
    std::shared_ptr<const Dictionary> extension;
    ime::TextView current;
    size_t tested = 0;
    for (unsigned i = 0; i < static_cast<unsigned>(Source::Count); ++i)
    {
        const auto file = baseDictionaries[static_cast<size_t>(Scheme::Wubi)][i].file;
        if (!file)
        {
            continue;
        }
        const auto source = static_cast<Source>(i);
        const auto name = wubiExtensionFile(source);
        if (current != name)
        {
            current = name;
            extension = Dictionary::load(data / name, Scheme::Wubi);
            require(extension != nullptr, "load Wanxiang Wubi extension");
            const auto code = source < Source::Rime98 ? "tfyl" : source < Source::RimeXsj ? "tgye" : "tgyt";
            require(contains(extension->decode(code), IME_TEXT("行为")), "use selected Wubi version's full codes");
        }
        const auto base = Dictionary::load(data / file, Scheme::Wubi);
        require(base != nullptr, "load Wubi base for extension");
        WubiTable table(*base);
        const auto code = source < Source::Rime98 ? "urtl" : "urte";
        const auto items = table.decode(code, {}, options, extension.get());
        require(contains(items, IME_TEXT("新质生产力")), "supplement each base with the corresponding Wanxiang table");
        const auto shared = table.decode("gywj", {}, options, extension.get());
        require(std::ranges::count(shared, IME_TEXT("平方公里"), &Candidate::text) == 1, "deduplicate shared words");
        if (source == Source::Rime)
        {
            auto words = table.decode("ggtt", {}, options, extension.get());
            Association association({}, {});
            association.rerank("ggtt", words);
            require(words.front().text == IME_TEXT("五笔") && contains(words, IME_TEXT("开玩笑")),
                    "protect the base after reranking");
        }
        ++tested;
    }
    require(tested == 15, "test all Wubi base combinations");
}

void testWubiDictionaries(const std::filesystem::path& data)
{
    for (ime::TextView file : {IME_TEXT("qq_wubi86.v1.dict"), IME_TEXT("sogou_wubi86.v1.dict"),
                               IME_TEXT("baidu_wubi.v1.dict"), IME_TEXT("jidian_wubi86.v1.dict")})
    {
        const auto dictionary = ime::Dictionary::load(data / file, ime::Scheme::Wubi);
        require(dictionary != nullptr, "load vendor Wubi dictionary");
        ime::InputSettings options;
        options.incomplete = false;
        const auto first = [&](const char* code, ime::TextView expected)
        {
            const auto candidates = dictionary->decode(code, options.charset, options);
            require(!candidates.empty() && candidates.front().text == expected, code);
        };
        first("a", IME_TEXT("工"));
        first("q", IME_TEXT("我"));
        first("aa", IME_TEXT("式"));
        first("wqiy", IME_TEXT("你"));
        first("wqvb", IME_TEXT("你好"));
        first("kkkk", file == IME_TEXT("jidian_wubi86.v1.dict") ? IME_TEXT("串口") : IME_TEXT("口"));
        if (file == IME_TEXT("baidu_wubi.v1.dict"))
        {
            first("ko", IME_TEXT("噗"));
        }
        if (file == IME_TEXT("sogou_wubi86.v1.dict"))
        {
            first("zex", IME_TEXT("(俄文字母小写)x"));
        }
    }
    using Source = ime::BaseDictionarySource;
    ime::InputSettings exact;
    exact.incomplete = false;
    for (size_t i = static_cast<size_t>(Source::Rime98); i < static_cast<size_t>(Source::Count); ++i)
    {
        const auto& table = ime::baseDictionaries[static_cast<size_t>(ime::Scheme::Wubi)][i];
        const auto dictionary = ime::Dictionary::load(data / table.file, ime::Scheme::Wubi);
        require(dictionary != nullptr, "load recoded Wubi dictionary");
        const auto has = [&](const char* code, ime::TextView word)
        {
            return contains(dictionary->decode(code, exact.charset, exact), word);
        };
        const bool is98 = i < static_cast<size_t>(Source::RimeXsj);
        require(has("q", IME_TEXT("我")) && has(is98 ? "trny" : "trxy", IME_TEXT("我")) &&
                    !has("trnt", IME_TEXT("我")) && has(is98 ? "te" : "tt", IME_TEXT("笔")) &&
                    has(is98 ? "teb" : "ttfn", IME_TEXT("笔")),
                "use target short and full character codes");
        require(has(is98 ? "tgye" : "tgyt", IME_TEXT("行为")) && !has("tfyl", IME_TEXT("行为")) &&
                    has(is98 ? "ggte" : "ggtt", IME_TEXT("五笔")) && has("ltif", IME_TEXT("输入法")) &&
                    has("kwwl", IME_TEXT("中华人民共和国")),
                "recode two-, three- and longer phrases from the target full codes");
        require(has("zex", IME_TEXT("(俄文字母小写)x")) ==
                    (i == static_cast<size_t>(Source::Sogou98) || i == static_cast<size_t>(Source::SogouXsj)),
                "keep Sogou symbol shortcuts only in Sogou dictionaries");
    }
}

void testDictionaryFormats(const std::filesystem::path& scratch, const std::filesystem::path& converter)
{
    using ime::Dictionary;
    constexpr auto scheme = ime::Scheme::Wubi;
    const auto legacy = scratch / IME_TEXT("legacy.dict");
    // One MIMEDIC1 entry with code "a", word "工" and score 1.0.
    constexpr char fixture[] = "MIMEDIC1\x01\0\0\0\x01\0\0\0"
                               "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\xf0\x3f"
                               "\x30\0\0\0\x32\0\0\0\x01\0\0\0\x01\0\0\0"
                               "a\0\xE5\x5D";
    std::ofstream(legacy, std::ios::binary).write(fixture, sizeof(fixture) - 1);
    require(!Dictionary::load(legacy, scheme), "the engine only accepts V2 dictionaries");
    const auto convert = [&converter](const std::filesystem::path& input, const std::filesystem::path& output)
    {
#ifdef _WIN32
        const auto from = IME_TEXT("\"") + input.native() + IME_TEXT("\"");
        const auto to = IME_TEXT("\"") + output.native() + IME_TEXT("\"");
        return _wspawnl(_P_WAIT, converter.c_str(), IME_TEXT("dict_convert"), from.c_str(), to.c_str(), nullptr);
#else
        const auto pid = fork();
        if (pid == 0)
        {
            execl(converter.c_str(), "dict_convert", input.c_str(), output.c_str(), nullptr);
            _exit(127);
        }
        int status{};
        return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    };
    const auto converted = scratch / IME_TEXT("converted dictionary.dict");
    require(convert(legacy, converted) == 0, "convert a V1 base dictionary");
    const auto mappedLegacy = Dictionary::load(converted, scheme);
    require(mappedLegacy && contains(mappedLegacy->decode("a"), IME_TEXT("工")), "read a converted V2 dictionary");
    require(convert(legacy, legacy) == 1 && std::filesystem::file_size(legacy) == sizeof(fixture) - 1,
            "do not overwrite the input");
    const auto rejected = scratch / IME_TEXT("rejected.dict");
    require(convert(converted, rejected) == 1 && !std::filesystem::exists(rejected), "reject a V2 input");
    std::filesystem::resize_file(legacy, sizeof(fixture) - 2);
    require(convert(legacy, rejected) == 1 && !std::filesystem::exists(rejected), "reject truncated V1 text");

    // Pinyin "ni hao", score 2.5, with an embedded source and a QQ selection.
    constexpr char pinyin[] = "MIMEDIC1\0\0\0\0\x01\0\0\0"
                              "\x05\0\0\0\0\0\0\0\0\0\0\0\0\0\x04\x40"
                              "\x30\0\0\0\x36\0\0\0\x05\0\0\0\x02\0\0\0"
                              "nihao\0\x60\x4f\x7d\x59";
    constexpr char trailer[] = "\x01\0\0\0\x03\0\0\0x\0a\0b\x01\0\0\0MIMECEL2\x0d\0\0\0";
    const auto merged = scratch / IME_TEXT("merged.dict");
    std::ofstream(legacy, std::ios::binary).write(pinyin, sizeof(pinyin) - 1).write(trailer, sizeof(trailer) - 1);
    require(convert(legacy, merged) == 0, "convert a merged V1 dictionary");
    const auto dictionary = Dictionary::load(merged, ime::Scheme::Pinyin);
    require(dictionary && contains(dictionary->decode("nh"), IME_TEXT("你好")),
            "preserve the pinyin abbreviation mask");
    const auto exact = dictionary->decode("nihao");
    require(!exact.empty() && exact.front().score == 2.5, "preserve the pinyin score");
    std::array<char, sizeof(trailer) - 1> tail{};
    std::ifstream stream(merged, std::ios::binary);
    stream.seekg(-static_cast<std::streamoff>(tail.size()), std::ios::end);
    require(stream.read(tail.data(), tail.size()) && std::memcmp(tail.data(), trailer, tail.size()) == 0 &&
                ime::selectedBaseDictionary(merged) == ime::BaseDictionarySource::Qq,
            "preserve embedded sources and selection byte for byte");
    std::filesystem::resize_file(legacy, std::filesystem::file_size(legacy) - 1);
    require(convert(legacy, rejected) == 1 && !std::filesystem::exists(rejected), "reject truncated source metadata");

    const auto source = scratch / IME_TEXT("blocks.txt");
    const auto output = scratch / IME_TEXT("blocks.dict");
    {
        std::ofstream file(source);
        for (int i = 0; i < 256; ++i)
        {
            file << "字" << i << "\ta\t1\n";
        }
        file << "末\tzz\t1\n";
    }
    require(Dictionary::compile(source, output, scheme, Dictionary::SourceFormat::Tsv), "compile two blocks");
    {
        const auto mapped = Dictionary::load(output, scheme);
        require(mapped && contains(mapped->decode("zz"), IME_TEXT("末")),
                "read the first entry in a partial second block");
        require(std::filesystem::file_size(output) < 257 * 32, "compact dictionary fits below legacy index size");
    }
    // The Wubi header and one shared double precede the score IDs.
    const auto corrupt = [](const std::filesystem::path& path, std::streamoff offset)
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(offset).put('\xff');
    };
    const auto invalidBlock = scratch / IME_TEXT("invalid-block.dict");
    std::filesystem::copy_file(output, invalidBlock);
    corrupt(output, 20 + 8);
    require(!Dictionary::load(output, scheme), "reject an invalid score ID");
    corrupt(invalidBlock, 20 + 8 + 257 * 4 + 4);
    require(!Dictionary::load(invalidBlock, scheme), "reject an invalid second block offset");
}

void testQpyd(const std::filesystem::path& scratch, const std::filesystem::path& data)
{
    using ime::CellDictionaryResult;
    constexpr size_t headerSize = 0x60;
    constexpr size_t payloadOffset = 0x70;
    const auto put = [](std::string& bytes, size_t offset, uint32_t value)
    {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    };
    const auto makeQpyd = [&put](std::string_view raw)
    {
        const auto rawLength = static_cast<mz_ulong>(raw.size());
        auto compressed = mz_compressBound(rawLength);
        std::string file(payloadOffset + compressed, '\0');
        require(mz_compress(reinterpret_cast<unsigned char*>(file.data() + payloadOffset), &compressed,
                            reinterpret_cast<const unsigned char*>(raw.data()), rawLength) == MZ_OK,
                "compress the QPYD sample");
        file.resize(payloadOffset + compressed);
        put(file, 0, 0x7d1ea609u);
        put(file, 4, 1);
        put(file, 0x38, payloadOffset);
        put(file, 0x3c, compressed);
        put(file, 0x40, rawLength);
        put(file, 0x44, 2);
        return file;
    };
    const auto write = [](const std::filesystem::path& path, std::string_view bytes)
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        require(static_cast<bool>(output), "write the QPYD fixture");
    };
    std::string raw(38, '\0');
    const uint8_t index[]{4, 4, 0, 0, 0, 0, 20, 0, 0, 0, 6, 4, 0, 0, 0, 0, 28, 0, 0, 0};
    std::memcpy(raw.data(), index, sizeof(index));
    std::memcpy(raw.data() + 20, "a'ba", 4);
    std::memcpy(raw.data() + 24, IME_TEXT("阿巴"), 4);
    std::memcpy(raw.data() + 28, "ni'hao", 6);
    std::memcpy(raw.data() + 34, IME_TEXT("你好"), 4);
    const auto file = makeQpyd(raw);
    const auto source = scratch / IME_TEXT("sample.qpyd");
    write(source, file);

    const auto wubi = ime::Scheme::Wubi;
    const auto base = data / IME_TEXT("wubi.v1.dict");
    const auto merged = scratch / IME_TEXT("qpyd") / base.filename();
    require(ime::importCellDictionary(base, merged, wubi, source) == CellDictionaryResult::Saved &&
                ime::listCellDictionaries(merged) == std::vector<ime::Text>{IME_TEXT("sample.qpyd")},
            "import the QPYD source into Wubi");
    const auto imported = ime::Dictionary::load(merged, wubi);
    require(imported && contains(imported->decode("bscn"), IME_TEXT("阿巴")), "generate a Wubi code for a QPYD word");

    const auto reject = [&](std::string_view bytes, const char* reason)
    {
        const auto broken = scratch / IME_TEXT("broken.qpyd");
        write(broken, bytes);
        require(ime::importCellDictionary(base, merged, wubi, broken) == CellDictionaryResult::InvalidSource &&
                    ime::Dictionary::load(merged, wubi, imported) == imported &&
                    ime::listCellDictionaries(merged) == std::vector<ime::Text>{IME_TEXT("sample.qpyd")},
                reason);
    };
    reject(std::string_view(file).substr(0, headerSize), "reject QPYD with its payload missing");
    auto invalid = file;
    put(invalid, 4, 2);
    reject(invalid, "reject an unsupported QPYD version");
    invalid = file + '\0';
    reject(invalid, "reject bytes following the QPYD payload");
    put(invalid, 0x3c, static_cast<uint32_t>(invalid.size() - payloadOffset));
    reject(invalid, "reject bytes following the zlib stream within the QPYD payload");
    reject(makeQpyd(raw + '\0'), "reject bytes following the last QPYD record");
    raw.insert(28, 1, '\0');
    put(raw, 16, 29);
    reject(makeQpyd(raw), "reject a gap between QPYD records");

    require(ime::removeCellDictionary(base, merged, wubi, ime::fileName(source)) == CellDictionaryResult::Saved,
            "remove the QPYD source from Wubi");
    const auto restored = ime::Dictionary::load(merged, wubi, imported);
    require(restored && !contains(restored->decode("bscn"), IME_TEXT("阿巴")) &&
                ime::listCellDictionaries(merged) == std::vector<ime::Text>{},
            "remove the generated Wubi phrase and forget the QPYD source");

    const auto pinyin = ime::Scheme::Pinyin;
    const auto pinyinBase = data / IME_TEXT("pinyin.v1.dict");
    const auto pinyinMerged = merged.parent_path() / pinyinBase.filename();
    require(ime::importCellDictionary(pinyinBase, pinyinMerged, pinyin, source) == CellDictionaryResult::Saved,
            "import the QPYD source into Pinyin");
    const auto pinyinDictionary = ime::Dictionary::load(pinyinMerged, pinyin);
    require(pinyinDictionary && contains(pinyinDictionary->decode("aba"), IME_TEXT("阿巴")),
            "decode a QPYD word using its Pinyin spelling");

    using ime::BaseDictionarySource;
    const auto tsv = scratch / IME_TEXT("alternate.txt");
    const auto alternate = scratch / IME_TEXT("alternate.v1.dict");
    std::ofstream(tsv) << "重启\tchong qi\t1\n";
    require(ime::Dictionary::compile(tsv, alternate, pinyin, ime::Dictionary::SourceFormat::Tsv),
            "compile an alternate base for switching");
    const auto selection = scratch / IME_TEXT("selection") / pinyinBase.filename();
    require(ime::selectBaseDictionary(alternate, selection, pinyin, BaseDictionarySource::Qq) &&
                ime::selectedBaseDictionary(selection) == BaseDictionarySource::Qq &&
                ime::listCellDictionaries(selection) == std::vector<ime::Text>{} &&
                !ime::Dictionary::load(selection, pinyin),
            "persist a selection without copying the base when no cells have been imported");
    require(ime::selectedBaseDictionary(pinyinMerged) == BaseDictionarySource::Rime &&
                ime::selectBaseDictionary(alternate, pinyinMerged, pinyin, BaseDictionarySource::Qq),
            "switch the base of a legacy Rime merged dictionary");
    const auto switched = ime::Dictionary::load(pinyinMerged, pinyin, pinyinDictionary);
    require(switched && switched != pinyinDictionary && contains(switched->decode("chongqi"), IME_TEXT("重启")) &&
                contains(switched->decode("aba"), IME_TEXT("阿巴")) &&
                ime::selectedBaseDictionary(pinyinMerged) == BaseDictionarySource::Qq &&
                ime::selectedBaseDictionary(merged) == BaseDictionarySource::Rime,
            "load the changed base, preserve cells, and keep the schemes independent");
    require(!ime::selectBaseDictionary(tsv, pinyinMerged, pinyin, BaseDictionarySource::Baidu) &&
                ime::removeCellDictionary(pinyinBase, pinyinMerged, pinyin, ime::fileName(source)) ==
                    CellDictionaryResult::Unavailable &&
                ime::Dictionary::load(pinyinMerged, pinyin, switched) == switched &&
                ime::selectedBaseDictionary(pinyinMerged) == BaseDictionarySource::Qq,
            "preserve the selection and cached dictionary if a switch or stale cell edit fails");
    require(ime::removeCellDictionary(alternate, pinyinMerged, pinyin, ime::fileName(source),
                                      BaseDictionarySource::Qq) == CellDictionaryResult::Saved &&
                ime::selectedBaseDictionary(pinyinMerged) == BaseDictionarySource::Qq &&
                ime::listCellDictionaries(pinyinMerged) == std::vector<ime::Text>{},
            "preserve the selected base across later cell edits");
}

void testCellDictionaries(const std::filesystem::path& scratch, const std::filesystem::path& data)
{
    using ime::CellDictionaryResult;
    const auto base = data / IME_TEXT("pinyin.v1.dict");
    const auto sogou = scratch / IME_TEXT("sample.scel");
    const auto qq = scratch / IME_TEXT("sample.qcel");
    const auto baidu = scratch / IME_TEXT("sample.bdict");
    const auto merged = scratch / IME_TEXT("cells") / IME_TEXT("pinyin.v1.dict");
    const auto writeDcs = [](const std::filesystem::path& path, bool extended)
    {
        std::ofstream output(path, std::ios::binary);
        const uint32_t header[]{0x1540, extended ? 0x01536dd2u : 0x01534344u, 1};
        const uint32_t counts[]{1, 2};
        const uint16_t words[]{2,     4,     0, extended ? uint16_t{413} : uint16_t{1}, 4, u'桌', u'啊', 1, u'甲', 4,
                               u'捉', u'阿', 0};
        const uint32_t syllables = 2;
        const uint16_t table[]{0, 8, u'z', u'h', u'u', u'o', 1, 2, u'a'};
        output.write(reinterpret_cast<const char*>(header), sizeof(header));
        output.seekp(0x120);
        output.write(reinterpret_cast<const char*>(counts), sizeof(counts));
        output.seekp(0x1540);
        output.write(reinterpret_cast<const char*>(&syllables), sizeof(syllables));
        output.write(reinterpret_cast<const char*>(table), sizeof(table));
        // The first word has one extension byte, so the next word starts at an odd offset.
        constexpr auto prefix = 8 * sizeof(uint16_t);
        output.write(reinterpret_cast<const char*>(words), prefix).put('\0');
        output.write(reinterpret_cast<const char*>(words + 9), 4 * sizeof(uint16_t));
    };
    writeDcs(sogou, false);
    writeDcs(qq, true);
    {
        std::ofstream output(baidu, std::ios::binary);
        const uint32_t header[]{0x74706962, 0x77736462, 1, 20170119, 0x1e8480};
        const uint16_t words[]{2,      0,      0x1313, 0x140c, u'爪',  0,      0x8002, 100,   0x1313, 0x140c, u'爪',
                               u'饵',  0x8003, 100,    0x1313, 0x140c, 0x1a13, u'爪',  u'饵', u'桌',  0x8005, 100,
                               0x1313, 0x140c, 0x1a13, 0x1b0c, 0x1b03, u'爪',  u'饵',  u'桌', u'阿',  u'法'};
        // Thirteen "zhuang" syllables exceed the engine's 64-letter limit.
        uint16_t longWord[28]{13, 0};
        std::fill_n(longWord + 2, 13, uint16_t{0x0013});
        std::fill_n(longWord + 15, 13, u'庄');
        const uint32_t section[]{0x350, sizeof(words) + sizeof(longWord)};
        const uint16_t text[]{0, 0, 2, 0,    u'n', u'i', 2,    0,     0,    1,     u'X', u'0', u'错',
                              4, 0, 0, 4,    u'Q', u'i', u'M', u'E',  u'Q', u'i',  u'M', u'E', 0,
                              0, 6, 2, u'Z', u'h', u'u', u'o', u'\'', u'A', u'桌', u'A'};
        const uint32_t tail[]{section[0] + section[1], sizeof(text), 0, sizeof(text), 5, 0, 4};
        output.write(reinterpret_cast<const char*>(header), sizeof(header));
        output.seekp(0x40);
        output.write(reinterpret_cast<const char*>(section), sizeof(section));
        output.seekp(0x60);
        output.write(reinterpret_cast<const char*>(tail), sizeof(tail));
        output.seekp(0x350);
        output.write(reinterpret_cast<const char*>(longWord), sizeof(longWord));
        output.write(reinterpret_cast<const char*>(words), sizeof(words));
        output.write(reinterpret_cast<const char*>(text), sizeof(text));
    }

    require(ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, sogou) == CellDictionaryResult::Saved,
            "import Sogou");
    const auto first = ime::Dictionary::load(merged, ime::Scheme::Pinyin);
    require(first && contains(first->decode("zhuoa"), IME_TEXT("桌啊")) &&
                contains(first->decode("zhuoa"), IME_TEXT("捉阿")) &&
                contains(first->decode("nihao"), IME_TEXT("你好")),
            "merged dictionary retains the base and decodes all homophones");
    require(ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, qq) == CellDictionaryResult::Saved &&
                ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, baidu) == CellDictionaryResult::Saved,
            "import QQ and Baidu while the previous dictionary is mapped");
    const auto all = ime::Dictionary::load(merged, ime::Scheme::Pinyin, first);
    require(all && all != first && ime::Dictionary::load(merged, ime::Scheme::Pinyin, all) == all &&
                contains(first->decode("zhuoa"), IME_TEXT("桌啊")) && contains(all->decode("zhuaer"), IME_TEXT("爪饵")),
            "reload a new file identity while the old mapping remains usable");
    require(contains(all->decode("qime"), IME_TEXT("QiME")) && contains(all->decode("zhuoa"), IME_TEXT("桌A")),
            "read both Baidu text layouts after skipping empty, invalid and overlong entries");
    const auto badBaidu = scratch / IME_TEXT("broken.bdict");
    const auto rejectBaidu = [&]
    {
        require(ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, badBaidu) ==
                        CellDictionaryResult::InvalidSource &&
                    ime::Dictionary::load(merged, ime::Scheme::Pinyin, all) == all,
                "reject malformed Baidu sections without replacing the current dictionary");
    };
    for (const auto& [offset, value] : {std::pair{0x60, 0x350u}, {0x70, 4u}, {0x78, 3u}, {0x78, 5u}})
    {
        std::filesystem::copy_file(baidu, badBaidu, std::filesystem::copy_options::overwrite_existing);
        std::ofstream(badBaidu, std::ios::binary | std::ios::in)
            .seekp(offset)
            .write(reinterpret_cast<const char*>(&value), sizeof(value));
        rejectBaidu();
    }
    std::filesystem::copy_file(baidu, badBaidu, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::resize_file(badBaidu, std::filesystem::file_size(baidu) - 1);
    rejectBaidu();
    {
        std::ofstream output(badBaidu, std::ios::binary);
        const uint32_t header[]{0x74706962, 0x77736462, 1, 20140114, 0x1e8480};
        const uint16_t emptyWord[]{1, 0, 0x1313, 0};
        output.write(reinterpret_cast<const char*>(header), sizeof(header));
        output.seekp(0x350);
        output.write(reinterpret_cast<const char*>(emptyWord), sizeof(emptyWord));
    }
    rejectBaidu();
    require(ime::listCellDictionaries(merged) == std::vector<ime::Text>{IME_TEXT("sample.scel"),
                                                                        IME_TEXT("sample.qcel"),
                                                                        IME_TEXT("sample.bdict")} &&
                ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, sogou) == CellDictionaryResult::Duplicate,
            "remember each source and reject duplicate names");
    const auto wubiBase = data / IME_TEXT("wubi.v1.dict");
    const auto wubiMerged = merged.parent_path() / wubiBase.filename();
    const auto wubi = ime::Scheme::Wubi;
    require(ime::importCellDictionary(wubiBase, wubiMerged, wubi, sogou) == CellDictionaryResult::Saved &&
                ime::importCellDictionary(wubiBase, wubiMerged, wubi, qq) == CellDictionaryResult::Saved &&
                ime::importCellDictionary(wubiBase, wubiMerged, wubi, baidu) == CellDictionaryResult::Saved,
            "import the three cell dictionary formats into Wubi");
    const auto wubiAll = ime::Dictionary::load(wubiMerged, wubi);
    require(wubiAll && contains(wubiAll->decode("wqvb"), IME_TEXT("你好")) &&
                contains(wubiAll->decode("hjkb"), IME_TEXT("桌啊")) &&
                contains(wubiAll->decode("rhqn"), IME_TEXT("爪饵")) &&
                contains(wubiAll->decode("rqhj"), IME_TEXT("爪饵桌")) &&
                contains(wubiAll->decode("rqhi"), IME_TEXT("爪饵桌阿法")),
            "retain the Wubi base and generate codes for two-, three-, and five-character phrases");
    require(ime::removeCellDictionary(wubiBase, wubiMerged, wubi, ime::fileName(baidu)) == CellDictionaryResult::Saved,
            "remove only the Wubi import");
    const auto wubiRemaining = ime::Dictionary::load(wubiMerged, wubi, wubiAll);
    require(wubiRemaining && wubiRemaining != wubiAll && contains(wubiRemaining->decode("hjkb"), IME_TEXT("桌啊")) &&
                !contains(wubiRemaining->decode("rhqn"), IME_TEXT("爪饵")) &&
                ime::Dictionary::load(merged, ime::Scheme::Pinyin, all) == all,
            "reload Wubi while retaining the other Wubi imports and the separate Pinyin dictionary");
    std::filesystem::resize_file(sogou, 0x1548);
    const auto broken = scratch / IME_TEXT("broken.scel");
    std::filesystem::rename(sogou, broken);
    require(ime::importCellDictionary(base, merged, ime::Scheme::Pinyin, broken) ==
                    CellDictionaryResult::InvalidSource &&
                ime::Dictionary::load(merged, ime::Scheme::Pinyin, all) == all,
            "a truncated import leaves the publish state unchanged");
    const auto jidian = ime::BaseDictionarySource::Jidian;
    require(!ime::selectBaseDictionary(base, merged, ime::Scheme::Pinyin, jidian),
            "Jidian cannot be selected for Pinyin");
    require(ime::selectBaseDictionary(data / IME_TEXT("jidian_wubi86.v1.dict"), wubiMerged, wubi, jidian) &&
                ime::selectedBaseDictionary(wubiMerged) == jidian,
            "switch to Jidian with existing cell dictionaries");
    const auto jidianMerged = ime::Dictionary::load(wubiMerged, wubi, wubiRemaining);
    require(jidianMerged && contains(jidianMerged->decode("aauj"), IME_TEXT("工单")) &&
                contains(jidianMerged->decode("hjkb"), IME_TEXT("桌啊")),
            "Jidian retains imported Wubi words");
    const auto xsj = ime::BaseDictionarySource::JidianXsj;
    require(!ime::selectBaseDictionary(base, merged, ime::Scheme::Pinyin, xsj) &&
                ime::selectBaseDictionary(data / IME_TEXT("jidian_wubixsj.v1.dict"), wubiMerged, wubi, xsj) &&
                ime::selectedBaseDictionary(wubiMerged) == xsj,
            "persist New Century only for Wubi");
    const auto xsjMerged = ime::Dictionary::load(wubiMerged, wubi);
    require(xsjMerged && contains(xsjMerged->decode("tgyt"), IME_TEXT("行为")) &&
                contains(xsjMerged->decode("hjkb"), IME_TEXT("桌啊")),
            "retain imported words after switching versions");
    const auto wanxiang = ime::BaseDictionarySource::Wanxiang;
    require(!ime::selectBaseDictionary(wubiBase, wubiMerged, wubi, wanxiang), "Wanxiang cannot be selected for Wubi");
    require(
        ime::selectBaseDictionary(data / IME_TEXT("wanxiang_pinyin.v1.dict"), merged, ime::Scheme::Pinyin, wanxiang) &&
            ime::selectedBaseDictionary(merged) == wanxiang,
        "switch to Wanxiang with existing cell dictionaries");
    const auto switched = ime::Dictionary::load(merged, ime::Scheme::Pinyin);
    require(switched && contains(switched->decode("nv"), IME_TEXT("女")) &&
                contains(switched->decode("damoxing"), IME_TEXT("大模型")) &&
                contains(switched->decode("nihang"), IME_TEXT("你行")) &&
                contains(switched->decode("shenzhenshinanshanqu"), IME_TEXT("深圳市南山区")) &&
                contains(switched->decode("zhuaer"), IME_TEXT("爪饵")),
            "Wanxiang retains single characters, phrases, alternate readings, places and imported words");
    const auto ice = ime::BaseDictionarySource::RimeIce;
    require(!ime::selectBaseDictionary(wubiBase, wubiMerged, wubi, ice), "Rime Ice cannot be selected for Wubi");
    require(ime::selectBaseDictionary(data / IME_TEXT("rime_ice_pinyin.v1.dict"), merged, ime::Scheme::Pinyin, ice) &&
                ime::selectedBaseDictionary(merged) == ice,
            "switch from Wanxiang to Rime Ice with existing cell dictionaries");
    const auto iceMerged = ime::Dictionary::load(merged, ime::Scheme::Pinyin, switched);
    require(iceMerged && iceMerged != switched && contains(iceMerged->decode("nv"), IME_TEXT("女")) &&
                contains(iceMerged->decode("bianyihuanjing"), IME_TEXT("编译环境")) &&
                contains(iceMerged->decode("damoxing"), IME_TEXT("大模型")) &&
                contains(iceMerged->decode("zhuaer"), IME_TEXT("爪饵")),
            "Rime Ice retains its character, base and extended tables alongside imported words");
    require(ime::selectBaseDictionary(base, merged, ime::Scheme::Pinyin, ime::BaseDictionarySource::Rime),
            "switch back to Rime");
    require(ime::removeCellDictionary(base, merged, ime::Scheme::Pinyin, IME_TEXT("sample.scel")) ==
                CellDictionaryResult::Saved,
            "remove an import even after the original moved");
    const auto remaining = ime::Dictionary::load(merged, ime::Scheme::Pinyin, all);
    require(remaining && contains(remaining->decode("zhuoa"), IME_TEXT("桌啊")), "keep words shared by another import");
    require(ime::removeCellDictionary(base, merged, ime::Scheme::Pinyin, IME_TEXT("sample.qcel")) ==
                    CellDictionaryResult::Saved &&
                ime::removeCellDictionary(base, merged, ime::Scheme::Pinyin, IME_TEXT("sample.bdict")) ==
                    CellDictionaryResult::Saved,
            "remove the remaining imports");
    const auto restored = ime::Dictionary::load(merged, ime::Scheme::Pinyin, remaining);
    require(restored && contains(restored->decode("nihao"), IME_TEXT("你好")) &&
                !contains(restored->decode("zhuoa"), IME_TEXT("桌啊")) &&
                !contains(restored->decode("zhuaer"), IME_TEXT("爪饵")) &&
                ime::listCellDictionaries(merged) == std::vector<ime::Text>{},
            "rebuild the base after the last removal");
}

} // namespace

#ifdef _WIN32
constexpr auto converterName = "dict_convert.exe";
int wmain(int argc, ime::Unit** argv)
{
    const auto processId = GetCurrentProcessId();
#else
constexpr auto converterName = "dict_convert";
int main(int argc, char** argv)
{
    const auto processId = getpid();
#endif
    if (argc != 2)
    {
        return 2;
    }
    try
    {
        namespace fs = std::filesystem;
        const fs::path data = argv[1];
        const auto pinyin = ime::Dictionary::load(data / IME_TEXT("pinyin.v1.dict"), ime::Scheme::Pinyin);
        const auto wubi = ime::Dictionary::load(data / IME_TEXT("wubi.v1.dict"), ime::Scheme::Wubi);
        require(pinyin && wubi, "licensed dictionaries load");
        CompositionFixture(ime::Scheme::Pinyin, data).testPinyin();
        CompositionFixture(ime::Scheme::Wubi, data).testWubi();
        require(ime::utf8(ime::utf16("甲𠀀乙")) == "甲𠀀乙" && ime::utf16("\x80").empty(), "strict UTF-16 conversion");
        testPinyinOptions(*pinyin);
        testBaiduPinyin(data);
        testWubiDictionaries(data);
        testWubiExtension(data);
        require(contains(pinyin->decode("nihao"), IME_TEXT("你好")), "pinyin word");
        require(contains(pinyin->decode("jintian"), IME_TEXT("今天")), "pinyin context");
        for (const char* code : {"pinyins", "pinyinsh"})
        {
            const auto candidates = pinyin->decode(code);
            require(!candidates.empty() && candidates.front().text.starts_with(IME_TEXT("拼音")), code);
            require(candidates.front().tokens.size() == 2 && candidates.front().tokens[0] == IME_TEXT("拼音"),
                    "partial tail preserves the decoded word boundary");
        }
        require(contains(pinyin->decode("pinyinshu"), IME_TEXT("拼音书")), "fully decoded tail");
        const auto full = pinyin->decode("zhidao");
        require(!full.empty() && full.front().text == IME_TEXT("知道"), "full pinyin stays first");
        for (const char* code : {"zhdao", "zhida", "zhid", "zhd", "zhido"})
        {
            auto candidates = pinyin->decode(code);
            candidates.resize(std::min(candidates.size(), ime::pageSize));
            require(contains(candidates, IME_TEXT("知道")), code);
        }
        require(!contains(pinyin->decode("zdao"), IME_TEXT("知道")), "keep the whole zh initial");
        require(contains(wubi->decode("wqvb"), IME_TEXT("你好")), "wubi word");
        require(contains(wubi->decode("wygd"), IME_TEXT("今天")), "wubi context");
        const auto numbers = ime::chineseNumberCandidates("010001");
        require(numbers.size() == 3 && numbers[0].text == IME_TEXT("零一零零零一") &&
                    numbers[1].text == IME_TEXT("一万零一") && numbers[2].text == IME_TEXT("壹万零壹"),
                "Chinese numbers preserve digits and format cardinal and financial candidates");
        require(ime::chineseNumberCandidates("10")[1].text == IME_TEXT("十"), "omit the leading one in ordinary tens");

        ime::Association starter(data / IME_TEXT("association.txt"), {});
        for (const auto& [dictionary, code] : {std::pair{pinyin, "zhonghua"}, std::pair{wubi, "khwx"}})
        {
            const auto candidates = dictionary->decode(code);
            const auto word = std::ranges::find(candidates, IME_TEXT("中华"), &ime::Candidate::text);
            require(word != candidates.end(), "decode a wiki context in both schemes");
            starter.commit(word->text, code, word->tokens, false);
            require(contains(starter.predictions(), IME_TEXT("人民")), "packaged wiki bigram");
            starter.commit(IME_TEXT("人民"), "", {IME_TEXT("人民")}, true);
            require(contains(starter.predictions(), IME_TEXT("共和国")), "packaged wiki trigram");
            starter.resetContext();
        }
        starter.commit(IME_TEXT("今天"), "jintian", {IME_TEXT("今天")}, false);
        require(contains(starter.predictions(), IME_TEXT("天气")), "static first-key prediction");
        starter.commit(IME_TEXT("天气"), "t", {IME_TEXT("天气")}, true);
        require(contains(starter.predictions(), IME_TEXT("很好")), "trigram prediction");
        starter.commit(IME_TEXT("12"), "", {}, false);
        require(starter.predictions().empty(), "numbers clear context");

        for (int i = 0; i < 4; ++i)
        {
            starter.commit(IME_TEXT("你好"), "nihao", {}, false);
            require(contains(starter.predictions(), IME_TEXT("世界")) &&
                        contains(starter.predictions(), IME_TEXT("朋友")),
                    "recall a known whole word without tokens");
            starter.commit(IME_TEXT("天气"), "tianqi", {IME_TEXT("天气")}, false);
        }
        starter.resetContext();
        starter.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你好")}, false);
        require(!contains(starter.predictions(), IME_TEXT("天气")), "fallback context does not teach a word pair");
        starter.commit(IME_TEXT("你好。今天天气"), "", {}, false);
        require(contains(starter.predictions(), IME_TEXT("很好")), "match an indexed segment after punctuation");
        starter.commit(IME_TEXT("我想"), "woxiang", {IME_TEXT("我想")}, false);
        require(contains(starter.predictions(), IME_TEXT("回家")), "match a whole dictionary candidate as a segment");
        std::vector<ime::Candidate> fallbackCandidates{{IME_TEXT("回话"), 1.1, false, {}},
                                                       {IME_TEXT("回家"), 1.0, false, {}}};
        starter.rerank("hui", fallbackCandidates);
        require(fallbackCandidates.front().text == IME_TEXT("回话"), "segment evidence is only used for predictions");
        for (const auto* text : {IME_TEXT("你好。"), IME_TEXT("未收录的词"), IME_TEXT("x你好")})
        {
            starter.commit(text, "", {}, false);
            require(starter.predictions().empty(), "empty and unknown segments produce no predictions");
        }

        for (int i = 0; i < 4; ++i)
        {
            starter.resetContext();
            starter.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你好")}, false);
            starter.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你好")}, false);
        }
        const auto& afterRepeat = starter.predictions();
        require(afterRepeat.size() == 2 && afterRepeat.front().text == IME_TEXT("世界") &&
                    afterRepeat.front().score == 1.0 && contains(afterRepeat, IME_TEXT("朋友")),
                "suppress the just-committed text before ranking the remaining predictions");
        std::vector<ime::Candidate> repeatCandidates{{IME_TEXT("你们"), 1.1, false, {}},
                                                     {IME_TEXT("你好"), 1.0, false, {}}};
        starter.rerank("n", repeatCandidates);
        require(repeatCandidates.front().text == IME_TEXT("你好"), "ordinary reranking keeps learned repeat evidence");

        const fs::path scratch = fs::temp_directory_path() / ("MinusIME-test-" + std::to_string(processId));
        require(fs::create_directory(scratch), "unique test directory");
        const auto db = scratch / IME_TEXT("assoc.sqlite3");
        struct TestFiles
        {
            fs::path db;
            ~TestFiles()
            {
                std::error_code ignored;
                fs::remove_all(db.parent_path(), ignored);
            }
        } files{db};
        testWubiSettings(scratch);
        {
            const auto file = scratch / IME_TEXT("phrases.sqlite3");
            ime::InputSettings options;
            options.undoWord = true;
            ime::Association memory({}, file);
            memory.configure(options);
            const auto learn = [&]
            {
                memory.commit(IME_TEXT("拼音剑减"), "pinyinjianjian",
                              {IME_TEXT("拼音"), IME_TEXT("剑"), IME_TEXT("减")}, false, false, true);
            };
            const auto recall = [&](ime::Association& session)
            {
                auto candidates = pinyin->decode("pinyinjianjian");
                session.rerank("pinyinjianjian", candidates);
                return candidates.front().text == IME_TEXT("拼音剑减");
            };
            learn();
            require(recall(memory), "recall a phrase outside the automatic candidates");
            memory.undoNewWord();
            require(!recall(memory), "undo a manually assembled phrase");
            options.forgetSentences = true;
            memory.configure(options);
            learn();
            require(!recall(memory), "respect disabled sentence learning");
            options.forgetSentences = false;
            memory.configure(options);
            learn();
            require(memory.save(), "save an assembled phrase");
            ime::Association restored({}, file);
            restored.configure(options);
            require(recall(restored), "recall an assembled phrase in a new session");
            restored.useUserDictionary(false);
            require(!recall(restored), "hide assembled phrases when skipping the user dictionary");
        }
        testMappedAssociation(scratch);
        testCellDictionaries(scratch, data);
        testQpyd(scratch, data);
        testExtractedDictionary(scratch);
        testDictionaryFormats(scratch, fs::absolute(argv[0]).parent_path() / converterName);

        const auto dictionaryFile = scratch / IME_TEXT("weights.yaml");
        std::ofstream(dictionaryFile) << "...\n坏\tq\t12suffix\n我\tq\t30\ttr\n你\tq\n好\tq\t\n"
                                         "中\tkkkk\t10\n囧\tkkkk\t20\n𰻞\tkkkk\t30\n";
        const auto compiledFile = scratch / IME_TEXT("weights.dict");
        require(ime::Dictionary::compile(dictionaryFile, compiledFile, ime::Scheme::Wubi),
                "compile fixture dictionary");
        const auto mapped = ime::Dictionary::load(compiledFile, ime::Scheme::Wubi);
        require(mapped && !ime::Dictionary::load(compiledFile, ime::Scheme::Pinyin), "check the mapped scheme");
        const auto weights = mapped->decode("q");
        require(weights.size() == 3 && weights.front().text == IME_TEXT("我") && !contains(weights, IME_TEXT("坏")),
                "validate the weight field without rejecting extra columns or omitted weights");
        require(mapped->decode("kkkk").size() == 3 && mapped->decode("kkkk", ime::CharacterSet::GBK).size() == 2 &&
                    mapped->decode("kkkk", ime::CharacterSet::GB2312).front().text == IME_TEXT("中"),
                "dictionary search respects the requested character set");
        ime::Association fourCode({}, scratch / IME_TEXT("wubi.sqlite3"));
        fourCode.commit(IME_TEXT("中"), "kkkk", {IME_TEXT("中")}, false, true);
        require(fourCode.save(), "save full-code single-character frequency");
        ime::Association reloadedFourCode({}, scratch / IME_TEXT("wubi.sqlite3"));
        auto collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions, 1, true);
        require(collisions.front().text == IME_TEXT("中"), "four-code frequency can promote a later-page candidate");
        collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions);
        require(collisions.front().text == IME_TEXT("𰻞"), "turning off four-code frequency restores ordinary ranking");
        reloadedFourCode.useUserDictionary(false);
        collisions = mapped->decode("kkkk");
        reloadedFourCode.rerank("kkkk", collisions, 1, true);
        require(collisions.front().text == IME_TEXT("𰻞"), "skipping the user dictionary disables learned reranking");
        const auto truncated = scratch / IME_TEXT("truncated.dict");
        fs::copy_file(compiledFile, truncated);
        fs::resize_file(truncated, fs::file_size(truncated) - 1);
        require(!ime::Dictionary::load(truncated, ime::Scheme::Wubi), "reject a truncated dictionary");
        const auto corpus = scratch / IME_TEXT("counts.txt");
        std::ofstream(corpus) << "-1 今天 下雨\n3 今天 天气\n10 下周 天气\n3 好 好\n4 好 你好\n";
        ime::Association counts(corpus, {});
        counts.commit(IME_TEXT("今天"), "jintian", {IME_TEXT("今天")}, false);
        require(!contains(counts.predictions(), IME_TEXT("下雨")), "negative frequency does not create a prediction");
        counts.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你"), IME_TEXT("好")}, false);
        require(!contains(counts.predictions(), IME_TEXT("你好")) && contains(counts.predictions(), IME_TEXT("好")),
                "compare the entire committed text, including multiple tokens");
        counts.resetContext();
        require(counts.predictions().empty(), "context reset clears the prediction cache");
        counts.commit(IME_TEXT("问好"), "wenhao", {IME_TEXT("问"), IME_TEXT("好")}, false);
        require(contains(counts.predictions(), IME_TEXT("你好")),
                "the previous commit can be predicted after new text");

        const auto limitCorpus = scratch / IME_TEXT("limits.txt");
        std::ofstream(limitCorpus)
            << "20 天气 甲\n20 天气 乙\n20 天气 丙\n20 天气 丁\n20 天气 戊\n20 天气 己\n20 天气 庚\n20 天气 辛\n"
               "10 天气 新词\n200 甲 乙 丙 丁 戊 己 庚 辛\n"
               "20 你好 世界\n15 你好 朋友\n10 你好 同学\n";
        ime::Association limited(limitCorpus, {}, 2);
        limited.commit(IME_TEXT("天气"), "tianqi", {IME_TEXT("天气")}, false);
        require(limited.predictions().size() == 1 && limited.predictions().front().text == IME_TEXT("新词"),
                "apply the background frequency filter before truncating the source");
        for (int i = 0; i < 4; ++i)
        {
            limited.resetContext();
            limited.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你好")}, false);
            limited.commit(IME_TEXT("伙伴"), "huoban", {IME_TEXT("伙伴")}, false);
        }
        limited.resetContext();
        limited.commit(IME_TEXT("你好"), "nihao", {IME_TEXT("你好")}, false);
        const auto& withLearned = limited.predictions();
        require(withLearned.size() == 4 && withLearned.back().text == IME_TEXT("伙伴") &&
                    withLearned.back().learnedPrediction,
                "keep a qualified lower-ranked personal prediction available to the candidate window");
        limited.useUserDictionary(false);
        require(!contains(limited.predictions(), IME_TEXT("伙伴")),
                "excluding the user dictionary clears personal predictions");

        ime::Association first({}, db);
        ime::Association second({}, db);
        require(first.predictions().empty(), "cold start without corpus");
        for (auto* session : {&first, &second})
        {
            session->commit(IME_TEXT("今天"), "jintian", {IME_TEXT("今天")}, false);
            session->commit(IME_TEXT("天气"), "tianqi", {IME_TEXT("天气")}, false);
            session->resetContext();
        }
        first.commit(IME_TEXT("今天天气"), "jintiantianqi", {IME_TEXT("今天"), IME_TEXT("天气")}, false);
        require(fs::create_directory(db), "block database creation");
        require(!first.save() && fs::remove(db), "failed save leaves the batch available to retry");
        require(first.save() && second.save(), "atomic merge of two sessions");
        ime::Association loaded({}, db);
        loaded.commit(IME_TEXT("今天"), "jintian", {IME_TEXT("今天")}, false);
        require(contains(loaded.predictions(), IME_TEXT("天气")), "three learned transitions survive reload");
        loaded.useUserDictionary(false);
        require(loaded.predictions().empty(), "skipping the user dictionary drops cached learned predictions");
        loaded.useUserDictionary(true);
        require(contains(loaded.predictions(), IME_TEXT("天气")),
                "re-enabling the user dictionary restores learned predictions");
        loaded.commit(IME_TEXT("你好"), "hello", {IME_TEXT("你好")}, true);
        loaded.resetContext();

        std::vector<ime::Candidate> items{{IME_TEXT("天启"), 1.1, false, {}}, {IME_TEXT("天气"), 1, false, {}},
                                          {IME_TEXT("你好"), 0.9, false, {}}, {IME_TEXT("甲"), 0.8, false, {}},
                                          {IME_TEXT("乙"), 0.7, false, {}},   {IME_TEXT("丙"), 0.6, false, {}},
                                          {IME_TEXT("丁"), 100, false, {}}};
        loaded.rerank("tianqi", items);
        require(items.size() == 7 && items.front().text == IME_TEXT("天气") && items.back().text == IME_TEXT("丁"),
                "typing memory reranks first page without changing membership");
        items = {{IME_TEXT("你们"), 1.1, false, {}}, {IME_TEXT("你好"), 1.0, false, {}}};
        loaded.rerank("hello", items);
        require(items.front().text == IME_TEXT("你们"), "prediction selection does not learn typed code");
        loaded.commit(IME_TEXT("今天"), "jintian", {IME_TEXT("今天")}, false);
        loaded.commit(IME_TEXT("你好"), "nihao", {}, false);
        require(loaded.predictions().empty(), "missing tokens clear context");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
