// ANTS-5734 — see languages.h.

#include "trace/languages.h"
#include "fileoutline.h"

#include <QHash>
#include <QList>

#include <initializer_list>

extern "C" {
const TSLanguage *tree_sitter_c();
const TSLanguage *tree_sitter_cpp();
const TSLanguage *tree_sitter_python();
const TSLanguage *tree_sitter_bash();
const TSLanguage *tree_sitter_lua();
const TSLanguage *tree_sitter_glsl();
const TSLanguage *tree_sitter_javascript();
const TSLanguage *tree_sitter_typescript();
const TSLanguage *tree_sitter_tsx();
const TSLanguage *tree_sitter_rust();
const TSLanguage *tree_sitter_go();
const TSLanguage *tree_sitter_java();
const TSLanguage *tree_sitter_c_sharp();
const TSLanguage *tree_sitter_ruby();
const TSLanguage *tree_sitter_qmljs();
const TSLanguage *tree_sitter_make();
const TSLanguage *tree_sitter_css();
const TSLanguage *tree_sitter_scala();
const TSLanguage *tree_sitter_zig();
const TSLanguage *tree_sitter_julia();
const TSLanguage *tree_sitter_objc();
const TSLanguage *tree_sitter_kotlin();
const TSLanguage *tree_sitter_cmake();
const TSLanguage *tree_sitter_haskell();
const TSLanguage *tree_sitter_r();
const TSLanguage *tree_sitter_nix();
const TSLanguage *tree_sitter_php();
const TSLanguage *tree_sitter_ocaml();
const TSLanguage *tree_sitter_ocaml_interface();
const TSLanguage *tree_sitter_elixir();
const TSLanguage *tree_sitter_dart();
const TSLanguage *tree_sitter_swift();
const TSLanguage *tree_sitter_perl();
const TSLanguage *tree_sitter_sql();
}

namespace trace {

const std::vector<Language> &languages() {
    static const std::vector<Language> all = {
        {"c", &tree_sitter_c},
        {"cpp", &tree_sitter_cpp},
        {"python", &tree_sitter_python},
        {"bash", &tree_sitter_bash},
        {"lua", &tree_sitter_lua},
        {"glsl", &tree_sitter_glsl},
        {"javascript", &tree_sitter_javascript},
        {"typescript", &tree_sitter_typescript},
        {"tsx", &tree_sitter_tsx},
        {"rust", &tree_sitter_rust},
        {"go", &tree_sitter_go},
        {"java", &tree_sitter_java},
        // Ship 3, first batch.
        {"c_sharp", &tree_sitter_c_sharp},
        {"ruby", &tree_sitter_ruby},
        {"qmljs", &tree_sitter_qmljs},
        {"make", &tree_sitter_make},
        {"css", &tree_sitter_css},
        // Ship 3, second batch.
        {"scala", &tree_sitter_scala},
        {"zig", &tree_sitter_zig},
        {"julia", &tree_sitter_julia},
        {"objc", &tree_sitter_objc},
        // Ship 3, third batch.
        {"kotlin", &tree_sitter_kotlin},
        {"cmake", &tree_sitter_cmake},
        {"haskell", &tree_sitter_haskell},
        {"r", &tree_sitter_r},
        {"nix", &tree_sitter_nix},
        // Ship 3, fourth batch.
        {"php", &tree_sitter_php},
        {"ocaml", &tree_sitter_ocaml},
        {"ocaml_interface", &tree_sitter_ocaml_interface},
        // Ship 3, fifth batch.
        {"elixir", &tree_sitter_elixir},
        {"dart", &tree_sitter_dart},
        {"swift", &tree_sitter_swift},
        {"perl", &tree_sitter_perl},
        {"sql", &tree_sitter_sql},
    };
    return all;
}

const TSLanguage *languageFor(const QString &id) {
    for (const Language &l : languages())
        if (id == QLatin1String(l.id)) return l.language();
    return nullptr;
}

namespace {

// Extension -> language id, for every § 2.3 language of every ship.
const QHash<QString, QString> &extensionMap() {
    static const QHash<QString, QString> map = [] {
        QHash<QString, QString> m;
        auto add = [&m](const char *id, std::initializer_list<const char *> exts) {
            for (const char *e : exts)
                m.insert(QString::fromLatin1(e), QString::fromLatin1(id));
        };
        add("c", {"c"});
        add("cpp", {"cpp", "cc", "cxx", "h", "hpp", "hh", "hxx"});
        add("python", {"py", "pyi"});
        add("bash", {"sh", "bash"});
        add("lua", {"lua"});
        for (const QString &e : FileOutline::glslExtensions())   // ANTS-3558
            m.insert(e, QStringLiteral("glsl"));
        add("javascript", {"js", "jsx", "mjs", "cjs"});
        add("typescript", {"ts", "mts", "cts"});
        add("tsx", {"tsx"});
        add("rust", {"rs"});
        add("go", {"go"});
        add("java", {"java"});
        // Ship 3, first batch.
        add("c_sharp", {"cs"});
        add("make", {"mk", "mak"});
        add("css", {"css"});
        add("ruby", {"rb"});
        add("qmljs", {"qml"});
        // Ship 3, second batch.
        add("scala", {"scala", "sc"});
        add("zig", {"zig"});
        add("julia", {"jl"});
        add("objc", {"m", "mm"});
        // Ship 3, third batch.
        add("kotlin", {"kt", "kts"});
        add("cmake", {"cmake"});
        add("haskell", {"hs"});
        add("r", {"r"});
        add("nix", {"nix"});
        // Ship 3, fourth batch.
        add("php", {"php"});
        add("ocaml", {"ml"});
        add("ocaml_interface", {"mli"});
        // Ship 3, fifth batch.
        add("elixir", {"ex", "exs"});
        add("dart", {"dart"});
        add("swift", {"swift"});
        add("perl", {"pl", "pm"});
        add("sql", {"sql"});
        add("asm", {"asm", "nasm", "inc"});   // ANTS-6779, as FileOutline::isAsmExt
        // Known, not vendored, so reported as no_grammar: an Elixir project often has some.
        add("erlang", {"erl", "hrl"});
        return m;
    }();
    return map;
}

}  // namespace

bool hasLineReader(const QString &id) { return id == QLatin1String("asm"); }

bool isKnownLanguage(const QString &id) {
    for (const QString &v : extensionMap())
        if (v == id) return true;
    return false;
}

QString langFamily(const QString &lang) {
    static const QHash<QString, QString> k = {
        {QStringLiteral("c"), QStringLiteral("cpp")},
        {QStringLiteral("objc"), QStringLiteral("cpp")},
        {QStringLiteral("typescript"), QStringLiteral("javascript")},
        {QStringLiteral("tsx"), QStringLiteral("javascript")},
        {QStringLiteral("ocaml_interface"), QStringLiteral("ocaml")}};
    return k.value(lang, lang);
}

QString languageForFile(const QString &fileName, const QByteArray &head) {
    if (fileName == QLatin1String("CMakeLists.txt")) return QStringLiteral("cmake");
    if (fileName == QLatin1String("Makefile") || fileName == QLatin1String("makefile") ||
        fileName == QLatin1String("GNUmakefile"))
        return QStringLiteral("make");
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot > 0)
        return extensionMap().value(fileName.mid(dot + 1).toLower());
    // FileOutline's shebang reader, so the outline and the trace agree.
    const QByteArray first = head.left(head.indexOf('\n'));
    if (FileOutline::isPythonShebang(first)) return QStringLiteral("python");
    if (FileOutline::isShShebang(first)) return QStringLiteral("bash");
    const QByteArray interp = FileOutline::shebangInterpreter(first);
    if (interp.startsWith("lua")) return QStringLiteral("lua");
    if (interp == "node") return QStringLiteral("javascript");
    if (interp == "perl") return QStringLiteral("perl");
    if (interp == "ruby") return QStringLiteral("ruby");
    if (interp == "php") return QStringLiteral("php");
    if (interp == "elixir") return QStringLiteral("elixir");
    if (interp == "dart") return QStringLiteral("dart");
    if (interp == "swift") return QStringLiteral("swift");
    return {};
}

}  // namespace trace
