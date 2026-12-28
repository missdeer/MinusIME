#pragma once

#include "cell_dictionary.h"

#include <windows.h>

#include <array>
#include <filesystem>
#ifdef MINUSIME_SKIN_TEST
#include <functional>
#endif
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace ime
{

#ifdef MINUSIME_SKIN_TEST
inline std::function<void(HDC, std::span<const DWORD>, HICON)> inspectLayer;
#endif

enum class SkinText
{
    Code,
    Normal,
    Selected,
    Prediction
};
enum class StatusButton
{
    Language,
    Width,
    Punctuation,
    Skin,
    Horizontal,
    Vertical,
    Settings,
    ResetSkin,
    CellDictionary,
    FirstDictionary
};
constexpr StatusButton dictionaryButton(BaseDictionarySource source)
{
    return static_cast<StatusButton>(static_cast<unsigned>(StatusButton::FirstDictionary) +
                                     static_cast<unsigned>(source));
}
inline constexpr UINT statusCommandFirst = 100;
inline constexpr wchar_t skinCacheVersion[] = L"2";
inline constexpr size_t maxCandidateOverlays = 16;
inline constexpr UINT maxAnimationFrames = 128;
inline constexpr UINT animationSheetLimit = 2048;
inline constexpr std::array statusFramePrefixes{L"", L"hover-", L"down-"};
inline constexpr std::array statusButtonPositions{L"button_language", L"button_width", L"button_punctuation",
                                                  L"button_skin"};
inline constexpr std::array<std::array<const wchar_t*, 2>, 4> statusButtonImages{{
    {L"status-en.png", L"status-zh.png"},
    {L"status-half.png", L"status-full.png"},
    {L"status-en-punctuation.png", L"status-zh-punctuation.png"},
    {L"status-skin.png", nullptr},
}};

struct SkinLine
{
    std::wstring text;
    SkinText role;
};

struct BaseDictionaryMenu
{
    std::array<bool, static_cast<size_t>(BaseDictionarySource::Count)> available{};
    BaseDictionarySource selected{};
};

void drawSkinPreview(const DRAWITEMSTRUCT& item, const std::filesystem::path& folder);
void resetSkin(HWND window, const std::filesystem::path& root);
bool selectSkin(HWND window, const std::filesystem::path& root);

class SkinWindows
{
  public:
    SkinWindows();
    ~SkinWindows();

    void load(const std::filesystem::path& root);
    void showCandidates(HWND owner, RECT caret, std::span<const SkinLine> lines, bool horizontal,
                        bool followCaret = true, bool topmost = true, bool singleLine = false, uint8_t fontSize = 1);
    void showStatus(HWND owner, Scheme scheme, std::wstring_view name, bool chinese, bool fullWidth,
                    bool chinesePunctuation, bool horizontal, void (*click)(void*, StatusButton, HWND), void* context,
                    BaseDictionaryMenu (*dictionaryMenu)(void*) noexcept = nullptr);
    void hideCandidates();
    void hideStatus();

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ime
