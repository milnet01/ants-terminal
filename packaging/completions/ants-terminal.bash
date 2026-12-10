# bash-completion for ants-terminal(1).
#
# Source of truth: this file. Installed by CMake to
#   ${CMAKE_INSTALL_DATAROOTDIR}/bash-completion/completions/ants-terminal
# which the bash-completion package sources on demand via its dynamic loader.
#
# CLI surface mirrored here is the same surface enumerated in the manpage and
# parsed in src/main.cpp: QCommandLineParser, except --export-roadmaps and
# --import-roadmap, read from argv before the app starts. Keep the three in sync.

_ants_terminal()
{
    local cur prev
    COMPREPLY=()
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"

    # --import-roadmap's second argument, <project-root>, is a directory.
    if [[ ${COMP_CWORD} -ge 2 && "${COMP_WORDS[COMP_CWORD-2]}" == --import-roadmap ]]; then
        compopt -o filenames 2>/dev/null
        mapfile -t COMPREPLY < <(compgen -d -- "${cur}")
        return 0
    fi

    # Freeform arguments get no completions; paths get files or directories.
    case "${prev}" in
        --new-plugin|--remote|--remote-tab|--remote-text|--remote-command|\
        --remote-title|--remote-lines|--remote-json)
            COMPREPLY=()
            return 0
            ;;
        --import-roadmap)
            compopt -o filenames 2>/dev/null
            mapfile -t COMPREPLY < <(compgen -f -- "${cur}")
            return 0
            ;;
        --export-roadmaps|--remote-cwd)
            compopt -o filenames 2>/dev/null
            mapfile -t COMPREPLY < <(compgen -d -- "${cur}")
            return 0
            ;;
        --remote-socket|--claude-session)
            compopt -o filenames 2>/dev/null
            mapfile -t COMPREPLY < <(compgen -f -- "${cur}")
            return 0
            ;;
    esac

    local opts="-h --help -v --version --quake --dropdown --new-plugin
        --export-roadmaps --import-roadmap --e2e --remote --remote-socket --remote-tab
        --remote-text --remote-cwd --remote-command --remote-title
        --remote-lines --remote-json --claude-session"
    mapfile -t COMPREPLY < <(compgen -W "${opts}" -- "${cur}")
    return 0
}

complete -F _ants_terminal ants-terminal
