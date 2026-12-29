#include <gtest/gtest.h>

#include "core/uninstaller/AppUninstallerEngine.h"
#include "core/uninstaller/AppUninstallerMonitor.h"

#include <filesystem>
#include <fstream>

using tools3000::core::AppUninstallerEngine;
using tools3000::core::InstalledAppItem;
using tools3000::core::LeftoverItem;

TEST(AppUninstallerEngineTest, NormalizeInstallDateHandlesStandardAndInvalidValues) {
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"20261220"), "2026-12-20");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"2025/04/09"), "2025-04-09");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"2024-01-31"), "2024-01-31");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"11/16/2026"), "2026-11-16");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"20/05/2026"), "2026-05-20");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L""), "");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"20261345"), "");
    EXPECT_EQ(AppUninstallerEngine::normalizeInstallDate(L"not-a-date"), "");
}

TEST(AppUninstallerEngineTest, NormalizeUninstallCommandHandlesQuotesSpacesAndMsiExec) {
    const auto quoted = AppUninstallerEngine::normalizeUninstallCommand(
        LR"("C:\Program Files\Demo App\uninstall.exe" /S --quiet)");
    EXPECT_TRUE(quoted.valid);
    EXPECT_FALSE(quoted.isMsiExec);
    EXPECT_EQ(quoted.exePath, LR"(C:\Program Files\Demo App\uninstall.exe)");
    EXPECT_EQ(quoted.args, L"/S --quiet");

    const auto unquotedSpaces = AppUninstallerEngine::normalizeUninstallCommand(
        LR"(C:\Program Files\Demo App\unins000.exe /VERYSILENT)");
    EXPECT_TRUE(unquotedSpaces.valid);
    EXPECT_EQ(unquotedSpaces.exePath, LR"(C:\Program Files\Demo App\unins000.exe)");
    EXPECT_EQ(unquotedSpaces.args, L"/VERYSILENT");

    const auto msiInstall = AppUninstallerEngine::normalizeUninstallCommand(
        LR"(MsiExec.exe /I{12345678-1234-1234-1234-1234567890AB})");
    EXPECT_TRUE(msiInstall.valid);
    EXPECT_TRUE(msiInstall.isMsiExec);
    EXPECT_EQ(msiInstall.args, L"/X{12345678-1234-1234-1234-1234567890AB}");

    const auto msiSpaced = AppUninstallerEngine::normalizeUninstallCommand(
        LR"(msiexec /i {ABCDEF01-0000-0000-0000-000000000001} /qb)");
    EXPECT_TRUE(msiSpaced.valid);
    EXPECT_TRUE(msiSpaced.isMsiExec);
    EXPECT_EQ(msiSpaced.args, L"/X {ABCDEF01-0000-0000-0000-000000000001} /qb");

    const auto emptyCmd = AppUninstallerEngine::normalizeUninstallCommand(L"   ");
    EXPECT_FALSE(emptyCmd.valid);
}

TEST(AppUninstallerEngineTest, StripIconLocationRemovesQuotesAndIndex) {
    const wchar_t* quotedWithZero = LR"("C:\Apps\Demo\demo.exe",0)";
    const wchar_t* unquotedNeg = LR"(C:\Apps\Demo\demo.exe,-12)";
    const wchar_t* quotedCommaPath = LR"("C:\Apps\Demo, v2\demo.exe")";
    EXPECT_EQ(AppUninstallerEngine::stripIconLocation(quotedWithZero), LR"(C:\Apps\Demo\demo.exe)");
    EXPECT_EQ(AppUninstallerEngine::stripIconLocation(unquotedNeg), LR"(C:\Apps\Demo\demo.exe)");
    EXPECT_EQ(AppUninstallerEngine::stripIconLocation(quotedCommaPath), LR"(C:\Apps\Demo, v2\demo.exe)");
    EXPECT_EQ(AppUninstallerEngine::stripIconLocation(L""), L"");
}

TEST(AppUninstallerEngineTest, ProtectedPathDenylistGuardsSystemAndSelfPaths) {
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L""));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Windows"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Windows\\System32\\notepad.exe"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Program Files"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Program Files (x86)"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\ProgramData"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Users"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Program Files\\WindowsApps\\Foo"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Program Files\\FuyuKit"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"C:\\Users\\Alice\\AppData\\Local\\Tools3000\\config.json"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedPath(L"D:\\Work", {L"D:\\Work\\FuyuKit"}));

    EXPECT_FALSE(AppUninstallerEngine::isProtectedPath(L"C:\\Program Files\\MySampleApp"));
    EXPECT_FALSE(AppUninstallerEngine::isProtectedPath(L"D:\\Apps\\LegacyDemoTool"));
}

TEST(AppUninstallerEngineTest, ProtectedRegistryKeyGuardsHivesSharedRootsAndSelf) {
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L""));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKLM\\Software"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKCU\\Software\\Microsoft"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKCU\\Software\\Tools3000\\Settings"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKCU\\Software\\FuyuKit\\State"));
    EXPECT_TRUE(AppUninstallerEngine::isProtectedRegistryKey(L"HKLM\\System\\CurrentControlSet\\Services"));

    EXPECT_FALSE(AppUninstallerEngine::isProtectedRegistryKey(L"HKCU\\Software\\AcmeCorp\\SampleWidget"));
    EXPECT_FALSE(AppUninstallerEngine::isProtectedRegistryKey(
        L"HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SampleWidget"));
}

TEST(AppUninstallerEngineTest, GenericTokensAndConfidenceTieringAvoidFalsePositives) {
    EXPECT_TRUE(AppUninstallerEngine::isGenericVendorToken(L"Microsoft"));
    EXPECT_TRUE(AppUninstallerEngine::isGenericVendorToken(L"Common Files"));
    EXPECT_TRUE(AppUninstallerEngine::isGenericVendorToken(L"x64"));
    EXPECT_FALSE(AppUninstallerEngine::isGenericVendorToken(L"Everything"));

    InstalledAppItem app;
    app.name = "Acme Studio 3.2 (x64)";
    app.publisher = "Acme Corp";

    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Anything", true, false, false), "high");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Anything", false, true, false), "high");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Acme Studio 3.2 (x64)", false, false, true), "high");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Acme Studio", false, false, true), "high");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Acme Studio", false, false, false), "medium");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"Microsoft", false, false, false), "reject");
    EXPECT_EQ(AppUninstallerEngine::classifyLeftoverConfidence(app, L"UnrelatedApp", false, false, false), "reject");
}

TEST(AppUninstallerEngineTest, OrphanDetectionAndCsvHtmlEscaping) {
    InstalledAppItem msix;
    msix.source = "msix";
    EXPECT_FALSE(AppUninstallerEngine::detectOrphanedUninstallEntry(msix));

    InstalledAppItem msi;
    msi.source = "win32";
    msi.uninstallString = R"(MsiExec.exe /X{00000000-0000-0000-0000-000000000000})";
    EXPECT_FALSE(AppUninstallerEngine::detectOrphanedUninstallEntry(msi));

    InstalledAppItem broken;
    broken.source = "win32";
    broken.uninstallString = R"("C:\NonExistent_FuyuKit_Test_Path_9999\uninstall.exe")";
    EXPECT_TRUE(AppUninstallerEngine::detectOrphanedUninstallEntry(broken));

    // CSV formula neutralization and quoting
    EXPECT_EQ(AppUninstallerEngine::escapeCsvCell("=CMD()"), "'=CMD()");
    EXPECT_EQ(AppUninstallerEngine::escapeCsvCell("Foo, \"Bar\""), "\"Foo, \"\"Bar\"\"\"");

    // HTML escaping
    EXPECT_EQ(AppUninstallerEngine::escapeHtml("<script>\"x\"&'y'</script>"),
              "&lt;script&gt;&quot;x&quot;&amp;&#39;y&#39;&lt;/script&gt;");

    // Reg serialization helpers
    EXPECT_EQ(AppUninstallerEngine::escapeRegString(LR"(C:\Foo\"Bar")"), R"(C:\\Foo\\\"Bar\")");
    EXPECT_EQ(AppUninstallerEngine::formatRegDword(0x1a), "dword:0000001a");
    const uint8_t bytes[] = {0x01, 0xAB, 0x0F};
    EXPECT_EQ(AppUninstallerEngine::formatRegBinary("hex", bytes, sizeof(bytes)), "hex:01,ab,0f");
}

TEST(AppUninstallerEngineTest, MatchesSearchAndOnlineSearchUrlAndRegistryParsing) {
    InstalledAppItem app;
    app.name = "Visual Studio Code";
    app.publisher = "Microsoft Corporation";
    app.version = "1.95.0";
    app.installLocation = R"(C:\Program Files\Microsoft VS Code)";

    EXPECT_TRUE(AppUninstallerEngine::matchesAppSearch(app, ""));
    EXPECT_TRUE(AppUninstallerEngine::matchesAppSearch(app, "studio"));
    EXPECT_TRUE(AppUninstallerEngine::matchesAppSearch(app, "vsc"));
    EXPECT_TRUE(AppUninstallerEngine::matchesAppSearch(app, "1.95"));
    EXPECT_FALSE(AppUninstallerEngine::matchesAppSearch(app, "blender"));

    const auto url = AppUninstallerEngine::buildOnlineSearchUrl("7-Zip", "Igor Pavlov");
    EXPECT_EQ(url.rfind(L"https://www.google.com/search?q=", 0), 0u);
    EXPECT_NE(url.find(L"7-Zip"), std::wstring::npos);

    void* root = nullptr;
    std::wstring hive, sub;
    EXPECT_TRUE(AppUninstallerEngine::parseFullRegistryPath(
        L"HKCU\\Software\\Acme\\Demo\\", root, hive, sub));
    EXPECT_EQ(hive, L"HKEY_CURRENT_USER");
    EXPECT_EQ(sub, L"Software\\Acme\\Demo");
    EXPECT_FALSE(AppUninstallerEngine::parseFullRegistryPath(L"BAD\\Sub", root, hive, sub));

    EXPECT_EQ(AppUninstallerEngine::sanitizeFilenameComponent("Foo:Bar/Baz*Qux"), "Foo_Bar_Baz_Qux");
}

TEST(AppUninstallerEngineTest, CleanupLeftoversRefusesProtectedTargetsFailClosed) {
    LeftoverItem badFile;
    badFile.id = "bad1";
    badFile.kind = "dir";
    badFile.path = R"(C:\Windows\System32)";

    LeftoverItem badReg;
    badReg.id = "bad2";
    badReg.kind = "reg_key";
    badReg.path = R"(HKLM\Software\Microsoft)";

    const auto res = AppUninstallerEngine::instance().cleanupLeftovers({badFile, badReg}, true, false);
    EXPECT_EQ(res.deletedCount, 0u);
    EXPECT_EQ(res.skippedCount, 2u);
}

TEST(AppUninstallerEngineTest, InferInstallDirectoryAndReadableSizeDirectory) {
    // Store/WindowsApps package subdir is readable for size, root is not
    EXPECT_FALSE(AppUninstallerEngine::isReadableSizeDirectory(L"C:\\Program Files\\WindowsApps"));
    EXPECT_TRUE(AppUninstallerEngine::isReadableSizeDirectory(
        L"C:\\Program Files\\WindowsApps\\Microsoft.WindowsTerminal_1.20.0.0_x64__8wekyb3d8bbwe"));
    EXPECT_FALSE(AppUninstallerEngine::isReadableSizeDirectory(L"C:\\Windows\\System32"));
    EXPECT_FALSE(AppUninstallerEngine::isReadableSizeDirectory(L"C:\\Program Files"));

    // UninstallString takes priority over DisplayIcon bin subfolder
    InstalledAppItem huorong;
    huorong.source = "win32";
    huorong.displayIcon = R"(D:\Systemtool\Huorong\Sysdiag\bin\HipsMain.exe)";
    huorong.uninstallString = R"(D:\Systemtool\Huorong\Sysdiag\uninst.exe)";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(huorong), LR"(D:\Systemtool\Huorong\Sysdiag)");

    InstalledAppItem game;
    game.source = "win32";
    game.uninstallString = R"("D:\Games\Wuthering Waves\uninst.exe")";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(game), LR"(D:\Games\Wuthering Waves)");

    InstalledAppItem music;
    music.source = "win32";
    music.uninstallString = R"(D:\Media\CloudMusic\UnInstall.exe)";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(music), LR"(D:\Media\CloudMusic)");

    // Reject generic container dirs and system executables
    InstalledAppItem badDownloads;
    badDownloads.source = "win32";
    badDownloads.uninstallString = R"(D:\Downloads\uninst.exe)";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(badDownloads), L"");

    InstalledAppItem badMsi;
    badMsi.source = "win32";
    badMsi.uninstallString = R"(MsiExec.exe /X{12345678-1234-1234-1234-1234567890AB})";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(badMsi), L"");

    // DisplayIcon bin folder steps up safely when UninstallString is absent
    InstalledAppItem iconOnly;
    iconOnly.source = "win32";
    iconOnly.displayIcon = R"(D:\Apps\SampleTool\bin\sample.exe,0)";
    EXPECT_EQ(AppUninstallerEngine::inferInstallDirectory(iconOnly), LR"(D:\Apps\SampleTool)");
}

TEST(AppUninstallerMonitorTest, NoiseFilteringProtectsSystemAndSelfWrites) {
    using tools3000::core::AppUninstallerMonitor;

    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L""));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"C:\\Users\\Alice\\AppData\\Local\\Temp\\setup123.exe"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"C:\\Windows\\Prefetch\\DEMO.pf"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"D:\\Systemtool\\FuyuKit\\FuyuKitCore.dll"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"C:\\Users\\Alice\\AppData\\Roaming\\FuyuKit\\uninstaller_traces\\foo.json"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"C:\\Users\\Alice\\AppData\\Local\\Google\\Chrome\\User Data\\Default\\Cache\\data_0"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"D:\\Apps\\Demo\\install.log"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoisePath(L"D:\\pagefile.sys"));

    EXPECT_FALSE(AppUninstallerMonitor::isNoisePath(L"D:\\Apps\\DemoApp\\DemoApp.exe"));
    EXPECT_FALSE(AppUninstallerMonitor::isNoisePath(L"C:\\Program Files\\Acme Studio\\bin\\studio.dll"));
    EXPECT_FALSE(AppUninstallerMonitor::isNoisePath(L"C:\\Users\\Alice\\Desktop\\Acme Studio.lnk"));

    EXPECT_TRUE(AppUninstallerMonitor::isNoiseRegistryKey(L"HKCU\\Software\\FuyuKit\\Config"));
    EXPECT_TRUE(AppUninstallerMonitor::isNoiseRegistryKey(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\RunMRU"));
    EXPECT_FALSE(AppUninstallerMonitor::isNoiseRegistryKey(L"HKLM\\Software\\Acme\\DemoStudio"));
}

TEST(AppUninstallerMonitorTest, CollapseTrackedPathsFoldsChildrenAndGuardsSiblings) {
    using tools3000::core::AppUninstallerMonitor;

    const std::vector<std::wstring> raw = {
        LR"(D:\Apps\Demo)",
        LR"(D:\Apps\Demo\bin)",
        LR"(D:\Apps\Demo\bin\demo.exe)",
        LR"(D:\Apps\Demo2\other.exe)",
        LR"(C:\Users\Alice\Desktop\Demo.lnk)",
        LR"(C:\Users\Alice\AppData\Local\Temp\junk.tmp)",
        LR"(C:\Windows\System32\protected.dll)",
    };

    const auto collapsed = AppUninstallerMonitor::collapseTrackedPaths(raw);
    ASSERT_EQ(collapsed.size(), 3u);
    EXPECT_EQ(collapsed[0], LR"(C:\Users\Alice\Desktop\Demo.lnk)");
    EXPECT_EQ(collapsed[1], LR"(D:\Apps\Demo)");
    EXPECT_EQ(collapsed[2], LR"(D:\Apps\Demo2\other.exe)");
}

TEST(AppUninstallerMonitorTest, DiffSnapshotsPickBestAppAndRoundTripJson) {
    using tools3000::core::AppUninstallerMonitor;
    using tools3000::core::InstallTraceRecord;
    using tools3000::core::RegValueSnapshotEntry;

    const auto addedKeys = AppUninstallerMonitor::diffSnapshotStrings(
        {"64|HKLM\\Software\\Old"},
        {"64|HKLM\\Software\\Old", "64|HKLM\\Software\\Acme\\Demo", "64|HKLM\\Software\\Acme\\Demo"});
    ASSERT_EQ(addedKeys.size(), 1u);
    EXPECT_EQ(addedKeys[0], "64|HKLM\\Software\\Acme\\Demo");

    const std::vector<RegValueSnapshotEntry> beforeVals = {
        {"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", "OneDrive", "64", "startup", false},
    };
    const std::vector<RegValueSnapshotEntry> afterVals = {
        {"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", "OneDrive", "64", "startup", false},
        {"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", "DemoApp", "64", "startup", false},
    };
    const auto addedVals = AppUninstallerMonitor::diffSnapshotValues(beforeVals, afterVals);
    ASSERT_EQ(addedVals.size(), 1u);
    EXPECT_EQ(addedVals[0].valueName, "DemoApp");

    InstalledAppItem vcRedist;
    vcRedist.name = "Microsoft Visual C++ 2022 Redistributable";
    vcRedist.isSystemComponent = true;

    InstalledAppItem targetApp;
    targetApp.name = "Acme Studio";
    targetApp.installLocation = R"(D:\Apps\Acme Studio)";

    const int picked = AppUninstallerMonitor::pickBestNewAppIndex(
        {vcRedist, targetApp}, L"AcmeStudioSetup_1.0", {LR"(D:\Apps\Acme Studio)"});
    EXPECT_EQ(picked, 1);

    EXPECT_EQ(AppUninstallerMonitor::classifyTrackedFileCategory(
                  LR"(D:\Apps\Acme Studio\app.exe)", LR"(d:\apps\acme studio)"),
              "install_dir");
    EXPECT_EQ(AppUninstallerMonitor::classifyTrackedFileCategory(
                  LR"(C:\Users\Alice\Desktop\Acme.lnk)", LR"(d:\apps\acme studio)"),
              "shortcuts");
    EXPECT_EQ(AppUninstallerMonitor::classifyTrackedFileCategory(
                  LR"(C:\Users\Alice\Documents\AcmeProj)", LR"(d:\apps\acme studio)"),
              "user_data");

    InstallTraceRecord rec;
    rec.summary.traceId = "win32_HKLM_64_AcmeStudio";
    rec.summary.appId = "win32:HKLM:64:AcmeStudio";
    rec.summary.appName = "Acme Studio";
    rec.summary.durationMs = 1234;
    rec.summary.overflowed = false;
    LeftoverItem li;
    li.id = "trace:dir:demo";
    li.kind = "dir";
    li.category = "install_dir";
    li.path = R"(D:\Apps\Acme Studio)";
    li.confidence = "high";
    li.reason = "install_trace";
    li.defaultSelected = true;
    rec.items.push_back(li);

    nlohmann::json serialized;
    ASSERT_TRUE(AppUninstallerMonitor::buildTraceRecordJson(rec, serialized));
    InstallTraceRecord parsed;
    ASSERT_TRUE(AppUninstallerMonitor::parseTraceRecordJson(serialized, parsed));
    EXPECT_EQ(parsed.summary.traceId, rec.summary.traceId);
    EXPECT_EQ(parsed.summary.appName, "Acme Studio");
    ASSERT_EQ(parsed.items.size(), 1u);
    EXPECT_EQ(parsed.items[0].reason, "install_trace");
    EXPECT_TRUE(parsed.items[0].defaultSelected);
}

TEST(AppUninstallerMonitorTest, SourceUrlSanitizationAndMetadataRoundTrip) {
    using tools3000::core::AppUninstallerMonitor;
    using tools3000::core::InstallTraceRecord;

    EXPECT_EQ(AppUninstallerMonitor::extractSafeHttpUrl("  HTTPS://user:secret@GitHub.com:443/org/repo/releases/setup.exe?a=1  "),
              "https://GitHub.com:443/org/repo/releases/setup.exe?a=1");
    EXPECT_EQ(AppUninstallerMonitor::extractUrlDomain("https://user:pass@Release-Assets.Example.com:8443/file.exe"),
              "release-assets.example.com");
    EXPECT_EQ(AppUninstallerMonitor::extractUrlDomain("http://[::1]:8080/installer.msi"), "::1");
    EXPECT_EQ(AppUninstallerMonitor::extractSafeHttpUrl("javascript:alert(1)"), "");
    EXPECT_EQ(AppUninstallerMonitor::extractSafeHttpUrl("file:///C:/Windows/System32/cmd.exe"), "");
    EXPECT_EQ(AppUninstallerMonitor::extractSafeHttpUrl("https://example.com/\r\nbad"), "");

    InstallTraceRecord rec;
    rec.summary.traceId = "win32_HKLM_64_FromDL";
    rec.summary.appId = "win32:HKLM:64:FromDL";
    rec.summary.appName = "FromDL";
    rec.summary.sourceType = "downloader";
    rec.summary.sourceUrl = "https://github.com/org/app/releases/download/v1/setup.exe";
    rec.summary.sourcePageUrl = "https://github.com/org/app/releases";
    rec.summary.sourceDomain = "github.com";
    rec.summary.sourceBrowser = "Chrome";
    rec.summary.downloadTaskId = 42;

    nlohmann::json serialized;
    ASSERT_TRUE(AppUninstallerMonitor::buildTraceRecordJson(rec, serialized));
    EXPECT_EQ(serialized.value("sourceDomain", ""), "github.com");
    EXPECT_EQ(serialized.value("downloadTaskId", uint64_t{0}), uint64_t{42});

    InstallTraceRecord parsed;
    ASSERT_TRUE(AppUninstallerMonitor::parseTraceRecordJson(serialized, parsed));
    EXPECT_EQ(parsed.summary.sourceType, "downloader");
    EXPECT_EQ(parsed.summary.sourceUrl, rec.summary.sourceUrl);
    EXPECT_EQ(parsed.summary.sourcePageUrl, rec.summary.sourcePageUrl);
    EXPECT_EQ(parsed.summary.sourceDomain, "github.com");
    EXPECT_EQ(parsed.summary.sourceBrowser, "Chrome");
    EXPECT_EQ(parsed.summary.downloadTaskId, uint64_t{42});

    // Legacy v1 trace JSON without source fields remains valid.
    nlohmann::json legacy = {
        {"version", 1},
        {"traceId", "legacy_1"},
        {"appId", "win32:HKCU:64:Legacy"},
        {"appName", "Legacy"},
        {"items", nlohmann::json::array()},
    };
    InstallTraceRecord legacyParsed;
    ASSERT_TRUE(AppUninstallerMonitor::parseTraceRecordJson(legacy, legacyParsed));
    EXPECT_EQ(legacyParsed.summary.sourceType, "");
    EXPECT_EQ(legacyParsed.summary.sourceUrl, "");
    EXPECT_EQ(legacyParsed.summary.downloadTaskId, uint64_t{0});
}
