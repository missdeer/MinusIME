#pragma once

#include <windows.h>

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace ime
{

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
    Dictionaries
};
inline constexpr UINT statusCommandFirst = 100;
inline constexpr wchar_t skinCacheVersion[] = L"2";
inline constexpr size_t maxCandidateOverlays = 16;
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

void selectSkin(HWND window, const std::filesystem::path& root);

class SkinWindows
{
  public:
    SkinWindows();
    ~SkinWindows();

    void load(const std::filesystem::path& root);
    void showCandidates(HWND owner, RECT caret, std::span<const SkinLine> lines, bool horizontal);
    void showStatus(HWND owner, std::wstring_view name, bool chinese, bool fullWidth, bool chinesePunctuation,
                    bool horizontal, void (*click)(void*, StatusButton, HWND), void* context,
                    bool manageDictionaries = false);
    void hideCandidates();
    void hideStatus();

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ime
