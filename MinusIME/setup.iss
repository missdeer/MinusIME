#if Scheme == "pinyin"
  #define Product "PinyinMinus"
  #define DisplayName "拼音减减"
  #define ProductIcon "pinyin.ico"
#elif Scheme == "wubi"
  #define Product "WubiMinus"
  #define DisplayName "五笔减减"
  #define ProductIcon "wubi.ico"
#elif Scheme == "combined"
  #define Product "MinusIME"
  #define DisplayName "减减输入法"
  #define ProductIcon "minusime.ico"
#else
  #error Unsupported input method
#endif

[Setup]
AppId=MinusIME.{#Product}
AppName={#DisplayName}
SetupIconFile=src\win32\{#ProductIcon}
UninstallDisplayIcon={app}\{#ProductIcon}
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\{#Product}
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
MinVersion=10.0
ArchitecturesAllowed=x86os or x64os
ArchitecturesInstallIn64BitMode=x64os
OutputDir=out\installers
OutputBaseFilename={#DisplayName}-{#AppVersion}-Setup
WizardStyle=modern
Compression=lzma2/ultra64
SolidCompression=yes

[Languages]
Name: "zhcn"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Messages]
#if Scheme == "combined"
FinishedLabel=已安装 [name]。请重新打开应用，按 Win+空格切换到拼音减减或五笔减减。
FinishedLabelNoIcons=已安装 [name]。请重新打开应用，按 Win+空格切换到拼音减减或五笔减减。
#else
FinishedLabel=已安装 [name]。请重新打开应用，按 Win+空格切换到 [name]。
FinishedLabelNoIcons=已安装 [name]。请重新打开应用，按 Win+空格切换到 [name]。
#endif

[Files]
Source: "src\win32\{#ProductIcon}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "out\x64\miniz-LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "out\x64\WebView2-LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "out\x86\MinusOnline-x86.exe"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\MinusOnline-x64.exe"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete; Check: IsWin64
Source: "out\x64\data\association.txt"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\association.bin"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\association-NOTICE.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wanxiang-NOTICE.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wanxiang-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
#if Scheme == "pinyin" || Scheme == "combined"
Source: "out\x64\data\pinyin-AUTHORS"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\pinyin-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\pinyin-aux.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\cnchar-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\pinyin_simp.dict.yaml"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\qq_pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\sogou_pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\baidu_pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wanxiang_pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\rime_ice_pinyin.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\rime_ice_pinyin.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\rime_ice-NOTICE.txt"; DestDir: "{app}\data"; Flags: ignoreversion
#endif
#if Scheme == "wubi" || Scheme == "combined"
Source: "out\x64\data\wubi-AUTHORS"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi-GPL-3.0"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi86.dict.yaml"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\qq_wubi86.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\sogou_wubi86.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\baidu_wubi.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\jidian_wubi86.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wanxiang_wubi86.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wanxiang_wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wanxiang_wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\jidian-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\qq_wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\sogou_wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\baidu_wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\jidian_wubi98.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\qq_wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\sogou_wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\baidu_wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\jidian_wubixsj.v1.dict"; DestDir: "{app}\data"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\data\wubi98-codes.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubixsj-codes.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi-codes-NOTICE.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "out\x64\data\wubi98-LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
#endif
Source: "out\x86\{#Product}.dll"; DestDir: "{app}"; DestName: "{#Product}32.dll"; Flags: 32bit regserver ignoreversion restartreplace uninsrestartdelete
Source: "out\x64\{#Product}.dll"; DestDir: "{app}"; Flags: 64bit regserver ignoreversion restartreplace uninsrestartdelete; Check: IsWin64
