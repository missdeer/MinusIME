#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C"
{
#endif
    typedef struct MinusSession MinusSession;
    typedef struct
    {
        int key;
        uint8_t ascii;
        bool shift, control, alternate, caps, repeated;
    } MinusKey;
    enum
    {
        MinusPrevious = 128,
        MinusNext,
        MinusUp,
        MinusDown,
        MinusLeftShift,
        MinusRightShift,
        MinusLeftCtrl,
        MinusRightCtrl,
        MinusLanguage,
        MinusWidth,
        MinusPunctuation,
        MinusCommit,
        MinusCancel
    };
    typedef struct
    {
        bool chinese, fullWidth, punctuation;
        int beep, selected, page, pages;
    } MinusState;
    typedef struct
    {
        bool chinese, fullWidth, punctuation, singleQuote, doubleQuote;
        int priorPunctuation;
    } MinusModes;
    MinusModes minusModes(MinusSession*);
    void minusRestoreModes(MinusSession*, MinusModes);
    void minusReload(MinusSession*);
    const char* minusRawCandidate(MinusSession*, int page, int row);
    bool minusFocusCandidate(MinusSession*, int page, int row);
    MinusSession* minusCreate(const char* data, const char* user, bool wubi);
    void minusDestroy(MinusSession*);
    bool minusKey(MinusSession*, MinusKey event);
    bool minusChoose(MinusSession*, int row);
    bool minusSave(MinusSession*);
    void minusBoundary(MinusSession*);
    MinusState minusState(MinusSession*);
    // Returned strings are borrowed until the next call on this session.
    const char* minusTitle(MinusSession*);
    typedef struct
    {
        const char *sequence, *word, *hint;
    } MinusParts;
    // Row -1 returns the preedit without numeric pagination.
    MinusParts minusParts(MinusSession*, int row);
    const char* minusOriginal(MinusSession*);
    const char* minusMarked(MinusSession*);
    const char* minusCommitted(MinusSession*);
    const char* minusCandidate(MinusSession*, int row, bool* prediction);
    int minusOption(MinusSession*, const char* key, int value);
    void minusApply(MinusSession*, const char* auxiliary);
    const char* minusBase(MinusSession*, int index);
    int minusSource(MinusSession*);
    int minusReadCells(MinusSession*);
    const char* minusCell(MinusSession*, int index);
    enum
    {
        MinusSelectBase,
        MinusImportCell,
        MinusRemoveCell
    };
    enum
    {
        MinusSaved,
        MinusInvalid,
        MinusDuplicate,
        MinusUnavailable
    };
    int minusUpdateDictionary(const char* data, const char* user, bool wubi, int action, int index,
                              const char* pathOrName);
    enum
    {
        MinusImport,
        MinusExport,
        MinusDelete,
        MinusRestore
    };
    bool minusEditWubi(MinusSession*, int action, int list, const char* path);
    const char* minusStats(MinusSession*, int range);
    const char* minusSkinPage(const char* url, const char* title);
    const char* minusFontSource(const char* family);
    bool minusSkin(const char* source, const char* folder);
    const char* minusBaiduScript(void);
    const char* minusLink(const char* url, bool dict, int kind);
#ifdef __cplusplus
}
#endif
