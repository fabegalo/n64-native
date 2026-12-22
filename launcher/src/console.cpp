// Nintendo 64 cartridges, driven through scripts/client.py (the Windows client): it
// verifies or builds the pinned toolchains, then prepares or plays one cartridge with
// the original IPL3, the Original GPU and, when supplied, the user's PIF handoff.
#include "console.hpp"

#include <QDir>
#include <QFileInfo>

namespace nl::console {
namespace {
const QString kPifNtsc = QStringLiteral("pif-ntsc");
const QString kPifMpal = QStringLiteral("pif-mpal");

// The probe stores each cartridge's video standard (from its header country code) as its region.
QString pif_role(const Entry& game) {
    if (game.region == QLatin1String("NTSC")) return kPifNtsc;
    if (game.region == QLatin1String("MPAL")) return kPifMpal;
    return {};
}

bool has_region(const QVector<Entry>& entries, const QString& region) {
    for (const auto& e : entries)
        if (e.kind == QLatin1String("game") && e.region == region) return true;
    return false;
}

int count_role(const QVector<Entry>& entries, const QString& role) {
    int count = 0;
    for (const auto& e : entries) count += e.kind == QLatin1String("firmware") && e.role == role;
    return count;
}

// Without a choice, prefer verified dumps over ones tagged bad, hacked or overdumped.
int dump_rank(const QString& path) {
    const QString name = QFileInfo(path).fileName().toLower();
    if (name.contains(QLatin1String("[!]"))) return 0;
    return name.contains(QLatin1Char('[')) ? 2 : 1;
}

QVariantMap pif_slot(const QVector<Entry>& entries, const QVariantMap& active, const QString& root, const QString& role) {
    const bool ntsc = role == kPifNtsc;
    const Entry* pif = active_firmware(entries, active, role);
    return {
        {QStringLiteral("role"), role},
        {QStringLiteral("title"), ntsc ? QStringLiteral("PIF ROM (NTSC)") : QStringLiteral("PIF ROM (MPAL)")},
        {QStringLiteral("icon"), QStringLiteral("cpu")},
        {QStringLiteral("description"),
         ntsc ? QStringLiteral("The 1,984-byte boot ROM of an NTSC console. When present, it supplies the verified "
                               "handoff to NTSC cartridges; without it the client uses a partial cold handoff.")
              : QStringLiteral("The 1,984-byte boot ROM of a Brazilian MPAL console, used the same way for MPAL "
                               "cartridges. Only NTSC has been exercised with a cartridge.")},
        {QStringLiteral("expected"), QStringLiteral("1,984 bytes, verified dump")},
        {QStringLiteral("requiredFor"), ntsc ? QStringLiteral("NTSC cartridges") : QStringLiteral("MPAL cartridges")},
        {QStringLiteral("folder"), QDir::toNativeSeparators(QDir(root).filePath(QStringLiteral("content/firmware")))},
        {QStringLiteral("ready"), pif != nullptr},
        {QStringLiteral("optional"), true},
        {QStringLiteral("optionalNote"), has_region(entries, ntsc ? QStringLiteral("NTSC") : QStringLiteral("MPAL"))
                                             ? QStringLiteral("Optional: games also start without it")
                                             : QStringLiteral("Not needed by your library yet")},
        {QStringLiteral("activeId"), pif ? pif->id : QString()},
        {QStringLiteral("activePath"), pif ? QDir::toNativeSeparators(pif->path) : QString()},
        {QStringLiteral("count"), count_role(entries, role)},
    };
}
} // namespace

QVariantMap brand() {
    return {{QStringLiteral("id"), QStringLiteral("n64")},
            {QStringLiteral("name"), QStringLiteral("n64-native")},
            {QStringLiteral("system"), QStringLiteral("Nintendo 64")},
            {QStringLiteral("tagline"), QStringLiteral("Original Nintendo 64 cartridges, offline native execution.")},
            {QStringLiteral("firmwarePage"), QStringLiteral("Firmware")},
            {QStringLiteral("contentWord"), QStringLiteral("cartridges")},
            {QStringLiteral("emptyHint"),
             QStringLiteral("Add .z64, .v64 or .n64 cartridge dumps you own, or a folder of them. "
                            "Drag and drop works too.")},
            {QStringLiteral("searchHint"), QStringLiteral("Search title or game code")},
            {QStringLiteral("repository"), QStringLiteral("https://github.com/fabegalo/n64-native")},
            {QStringLiteral("bannerAspect"), 4.4},
            {QStringLiteral("gameFolder"), QStringLiteral("content/roms")},
            {QStringLiteral("evidence"), QStringLiteral("STATUS.md")},
            {QStringLiteral("usesBuildDir"), false},
            {QStringLiteral("keyBindings"), false},
            {QStringLiteral("updates"), false},
            {QStringLiteral("cpu"), QStringLiteral("VR4300 · RSP · RDP")}};
}

QStringList scan_suffixes() { return {QStringLiteral("z64"), QStringLiteral("v64"), QStringLiteral("n64"), QStringLiteral("bin"),
                                      QStringLiteral("rom"), QStringLiteral("pif")}; }
QStringList default_folders() { return {QStringLiteral("content/roms"), QStringLiteral("content/firmware")}; }
// What scripts/client.py checks before it builds a missing toolchain: Visual Studio supplies
// CMake, Ninja, the C++ library and the Windows SDK (rc). The client installs the pinned Clang; the Vulkan SDK supplies glslc for the original GPU's shaders.
QStringList build_tools() {
    return {QStringLiteral("git"), QStringLiteral("cmake"), QStringLiteral("ninja"), QStringLiteral("rc"),
            QStringLiteral("glslc")};
}
QStringList file_filters() {
    return {QStringLiteral("Nintendo 64 cartridges (*.z64 *.v64 *.n64)"), QStringLiteral("PIF ROM (*.bin *.rom *.pif)"),
            QStringLiteral("All files (*)")};
}

QString cli_path(const QString& root) {
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("n64-native.exe");
#else
    const QString name = QStringLiteral("n64-native");
#endif
    for (const auto& candidate : {QDir(root).filePath(name), QDir(root).filePath(QStringLiteral(".local/build/release/") + name)})
        if (QFileInfo(candidate).isFile()) return candidate;
    return {};
}

const Entry* active_firmware(const QVector<Entry>& entries, const QVariantMap& active, const QString& role) {
    const QString chosen = active.value(role).toString();
    const Entry* first = nullptr;
    for (const auto& e : entries) {
        if (e.kind != QLatin1String("firmware") || e.role != role || !e.ready()) continue;
        if (e.id == chosen) return &e;
        if (!first || dump_rank(e.path) < dump_rank(first->path) || (dump_rank(e.path) == dump_rank(first->path) && e.path < first->path))
            first = &e;
    }
    return first;
}

QVariantList firmware_slots(const QVector<Entry>& entries, const QVariantMap& active, const QString& root) {
    return {pif_slot(entries, active, root, kPifNtsc), pif_slot(entries, active, root, kPifMpal)};
}

Command command(const Entry& entry, const QString& mode, const QVector<Entry>& entries, const QVariantMap& active,
                const QJsonObject& settings, const QString& root) {
    Q_UNUSED(settings)
    Command result;
    if (entry.kind != QLatin1String("game") || !entry.ready()) {
        result.error = QStringLiteral("This cartridge cannot be prepared");
        return result;
    }
    // Paths reach the client as environment data; only the fixed command line is parsed by cmd.exe.
    result.arguments = {QDir::toNativeSeparators(QDir(root).filePath(QStringLiteral("scripts/client.py")))};
    result.developer_shell = true;
    result.environment.insert(QStringLiteral("N64_NATIVE_ACTION"), mode == QLatin1String("play") ? QStringLiteral("run") : QStringLiteral("prepare"));
    result.environment.insert(QStringLiteral("N64_NATIVE_ROM"), QDir::toNativeSeparators(entry.path));
    // A PIF hands off only to cartridges of its own video standard.
    const QString role = pif_role(entry);
    if (const Entry* pif = role.isEmpty() ? nullptr : active_firmware(entries, active, role))
        result.environment.insert(QStringLiteral("N64_NATIVE_PIF"), QDir::toNativeSeparators(pif->path));
    return result;
}

QString initial_stage(const QString& mode) {
    Q_UNUSED(mode)
    return QStringLiteral("Checking the toolchains");
}

// The client names each toolchain it builds; Ninja prints [n/m]; the final line is the JSON report.
QString stage(const QString& line, const QString& mode) {
    if (line.startsWith(QLatin1String("Preparing bootstrap_llvm"))) return QStringLiteral("Installing the pinned compiler");
    if (line.startsWith(QLatin1String("Preparing bootstrap_aot"))) return QStringLiteral("Building the offline compiler");
    if (line.startsWith(QLatin1String("Preparing bootstrap_gpu"))) return QStringLiteral("Building the Original GPU");
    if (line.startsWith(QLatin1String("Preparing bootstrap_session"))) return QStringLiteral("Building the session adapter");
    if (line.startsWith(QLatin1String("Discovering startup code"))) return QStringLiteral("Discovering the startup code");
    if (line.startsWith(QLatin1Char('{')) && line.contains(QLatin1String("\"preparation\"")))
        return mode == QLatin1String("play") ? QStringLiteral("Session ended") : QStringLiteral("Prepared");
    if (line.contains(QLatin1String("clang-cl")) || line.contains(QLatin1String("Building CXX")))
        return QStringLiteral("Compiling the cartridge");
    return {};
}

bool host_supported() {
#if defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}
} // namespace nl::console
