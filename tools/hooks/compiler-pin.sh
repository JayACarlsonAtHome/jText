#!/usr/bin/env bash
#
# compiler-pin.sh: the GCC and Clang this machine builds with, pinned.
#
# The pin lives OUTSIDE every repository, beside them like SQL_Secrets:
#   <base>/Compiler_Pins/compilers.pin.jtext     (<base>: the folder the repositories are in;
#                                                 COMPILER_PINS names another file)
# so removing the git folder starts over. One row per machine (by hostname: a folder shared by
# several machines keeps each one's pin). The same file is in Qlite, jText and jText_GUI
# (tools/hooks/); their pre-push gates source it and call pin_compilers.
#
#   pin_compilers ROOT    sets GCC and CLANG to the pinned compilers' paths:
#     - no row for this machine: pins the newest GCC and Clang found (GCC 15+, Clang 21+)
#     - the pinned one is gone (or is another major version now): stops, says how to re-pin
#     - a newer major version is installed: asks on the terminal whether to upgrade the pin;
#       with no terminal, keeps the pin and says how to upgrade
#     STRICT_GCC / STRICT_CLANG override the pin for one run.
#
# By hand:  tools/hooks/compiler-pin.sh --show      this machine's pin and what is installed
#           tools/hooks/compiler-pin.sh --upgrade   move the pin to the newest installed
#           tools/hooks/compiler-pin.sh --repin     forget this machine's pin and pin again

MIN_GCC=15
MIN_CLANG=21

# _cp_found KIND: "major version path" lines, one per compiler found (newest first).
_cp_found() {
    local kind=$1 c dir v real seen=""
    {
        if [[ $kind == gcc ]]; then
            for dir in ${PATH//:/ }; do
                for c in "$dir"/g++ "$dir"/g++-[0-9]*; do if [[ -x $c ]]; then echo "$c"; fi; done
            done
            for c in /opt/rh/gcc-toolset-*/root/usr/bin/g++; do if [[ -x $c ]]; then echo "$c"; fi; done
        else
            for dir in ${PATH//:/ }; do
                for c in "$dir"/clang++ "$dir"/clang++-[0-9]*; do if [[ -x $c ]]; then echo "$c"; fi; done
            done
        fi
    } 2>/dev/null | while read -r c; do
        # the name is kept as found (clang++ is a link to clang-NN, which as clang-NN would be the
        # C driver); the resolved file only tells duplicates apart
        real=$(readlink -f "$c")
        [[ " $seen " == *" $real "* ]] && continue
        seen="$seen $real"
        if [[ $kind == gcc ]]; then v=$("$c" -dumpfullversion -dumpversion 2>/dev/null | sed -n 1p)
        else v=$("$c" -dumpversion 2>/dev/null | sed -n 1p); fi
        if [[ $v =~ ^[0-9]+ ]]; then echo "${v%%.*} $v $c"; fi
    done | sort -k1,1nr -k2,2Vr
}

_cp_file() { echo "${COMPILER_PINS:-$(cd "$1/.." && pwd)/Compiler_Pins/compilers.pin.jtext}"; }

# _cp_rows FILE: the data rows "id|host|gcc_version|gcc_path|clang_version|clang_path|pinned"
_cp_rows() { [[ -f $1 ]] && sed -n 's/^ *1\. #|# //p' "$1"; }

# _cp_write FILE ROWS...: the whole file, rows renumbered from 1
_cp_write() {
    local file=$1; shift
    local tmp="$file.tmp" id=0 row
    mkdir -p "$(dirname "$file")"
    {
        echo "//File:    compilers.pin.jtext"
        echo "//Purpose: The GCC and Clang each machine builds with, pinned. Outside every repository (like"
        echo "//         SQL_Secrets), so removing the git folder starts over. One row per machine (hostname)."
        echo "//         Written by tools/hooks/compiler-pin.sh (Qlite, jText, jText_GUI). Values never contain '|'."
        echo "//"
        echo "=== jText File ==="
        echo " 1. #?# compilers.pin"
        echo " 3. #?# Pinned compilers per machine"
        echo ""
        echo ""
        echo "=== Section: pins ==="
        echo ""
        echo ""
        echo "=== Fields ==="
        echo " 1. #/# id/Identity(1,1)/Not Null"
        echo " 2. #/# host/String/Not Null          # uname -n"
        echo " 3. #/# gcc_version/String/Not Null   # when pinned; the major version is what is held"
        echo " 4. #/# gcc_path/String/Not Null"
        echo " 5. #/# clang_version/String/Not Null"
        echo " 6. #/# clang_path/String/Not Null"
        echo " 7. #/# pinned/String/Not Null        # date of the last pin or upgrade"
        echo "=== End Fields ==="
        echo ""
        echo ""
        echo "=== Data ==="
        for row in "$@"; do
            id=$((id + 1))
            echo "1. #|# $id|${row#*|}"
            echo ""
        done
        echo "=== End Data ==="
        echo "=== End Section ==="
        echo "=== End File ==="
    } > "$tmp" && mv "$tmp" "$file"
}

# _cp_newest KIND MIN: "major version path" of the newest at least MIN, or nothing
_cp_newest() { _cp_found "$1" | awk -v min="$2" '$1 >= min' | sed -n 1p; }

# _cp_set FILE HOST GCCLINE CLANGLINE: write this machine's row (others kept)
_cp_set() {
    local file=$1 host=$2 g=$3 c=$4 rows=() row
    while IFS= read -r row; do
        [[ -n $row ]] || continue
        IFS='|' read -r _ h _ <<< "$row"
        [[ $h == "$host" ]] || rows+=("$row")
    done < <(_cp_rows "$file")
    read -r _ gv gp <<< "$g"
    read -r _ cv cp <<< "$c"
    rows+=("0|$host|$gv|$gp|$cv|$cp|$(date +%F)")
    _cp_write "$file" "${rows[@]}"
}

# _cp_ask QUESTION: yes from the terminal; no when there is none
_cp_ask() {
    local ans=""
    { exec 3<> /dev/tty; } 2>/dev/null || return 1
    printf '%s [y/N] ' "$1" >&3
    read -r ans <&3 || ans=""
    exec 3>&-
    [[ $ans == [yY] || $ans == [yY][eE][sS] ]]
}

pin_compilers() {
    local root=$1 file host row gv gp cv cp ng nc gmaj cmaj
    file=$(_cp_file "$root")
    host=$(uname -n)
    ng=$(_cp_newest gcc "$MIN_GCC")
    nc=$(_cp_newest clang "$MIN_CLANG")
    row=$(_cp_rows "$file" | awk -F'|' -v h="$host" '$2 == h' | sed -n 1p)
    if [[ -z $row ]]; then
        if [[ -z $ng || -z $nc ]]; then
            echo "[compiler-pin] no GCC $MIN_GCC+ and Clang $MIN_CLANG+ found to pin on $host (bsir.sh installs them)" >&2
            return 1
        fi
        _cp_set "$file" "$host" "$ng" "$nc" || return 1
        row=$(_cp_rows "$file" | awk -F'|' -v h="$host" '$2 == h' | sed -n 1p)
        echo "[compiler-pin] $host pinned: GCC ${ng#* } and Clang ${nc#* }  ($file)"
    fi
    IFS='|' read -r _ _ gv gp cv cp _ <<< "$row"
    gmaj=${gv%%.*}; cmaj=${cv%%.*}
    # a newer major version: ask to upgrade the pin
    local up_g="" up_c=""
    [[ -n $ng && ${ng%% *} -gt $gmaj ]] && up_g=$ng
    [[ -n $nc && ${nc%% *} -gt $cmaj ]] && up_c=$nc
    if [[ -n $up_g || -n $up_c ]]; then
        local what=""
        [[ -n $up_g ]] && what="GCC $(cut -d' ' -f2 <<< "$up_g") (pinned: GCC $gv)"
        [[ -n $up_c ]] && what="${what:+$what, }Clang $(cut -d' ' -f2 <<< "$up_c") (pinned: Clang $cv)"
        if _cp_ask "[compiler-pin] Newer on $host: $what. Upgrade the pin?"; then
            _cp_set "$file" "$host" "${up_g:-$gmaj $gv $gp}" "${up_c:-$cmaj $cv $cp}" || return 1
            if [[ -n $up_g ]]; then read -r gmaj gv gp <<< "$up_g"; fi
            if [[ -n $up_c ]]; then read -r cmaj cv cp <<< "$up_c"; fi
            echo "[compiler-pin] pin upgraded: GCC $gv, Clang $cv"
        else
            echo "[compiler-pin] keeping the pin (GCC $gv, Clang $cv); newer: $what. Upgrade: tools/hooks/compiler-pin.sh --upgrade"
        fi
    fi
    # the pinned ones must still be there, at the pinned major version
    local have
    have=$("$gp" -dumpfullversion -dumpversion 2>/dev/null | sed -n 1p)
    if [[ -z $have || ${have%%.*} != "$gmaj" ]]; then
        echo "[compiler-pin] pinned GCC $gv ($gp) is gone on $host${have:+ (it is $have now)}: tools/hooks/compiler-pin.sh --repin" >&2
        return 1
    fi
    have=$("$cp" -dumpversion 2>/dev/null | sed -n 1p)
    if [[ -z $have || ${have%%.*} != "$cmaj" ]]; then
        echo "[compiler-pin] pinned Clang $cv ($cp) is gone on $host${have:+ (it is $have now)}: tools/hooks/compiler-pin.sh --repin" >&2
        return 1
    fi
    GCC="${STRICT_GCC:-$gp}"
    CLANG="${STRICT_CLANG:-$cp}"
    echo "[compiler-pin] building with GCC $gv ($GCC), Clang $cv ($CLANG)"
}

# run by hand
if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    set -euo pipefail
    root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
    file=$(_cp_file "$root"); host=$(uname -n)
    case "${1:---show}" in
        --show)
            echo "pin file: $file"
            echo "this machine ($host): $(_cp_rows "$file" | awk -F'|' -v h="$host" '$2 == h {print "GCC "$3" ("$4"), Clang "$5" ("$6"), pinned "$7}' | sed -n 1p)"
            echo "installed GCC:";   _cp_found gcc   | sed 's/^/  /'
            echo "installed Clang:"; _cp_found clang | sed 's/^/  /' ;;
        --upgrade|--repin)
            ng=$(_cp_newest gcc "$MIN_GCC"); nc=$(_cp_newest clang "$MIN_CLANG")
            [[ -n $ng && -n $nc ]] || { echo "no GCC $MIN_GCC+ and Clang $MIN_CLANG+ found" >&2; exit 1; }
            _cp_set "$file" "$host" "$ng" "$nc"
            echo "$host pinned: GCC ${ng#* } and Clang ${nc#* }  ($file)" ;;
        *) echo "usage: $0 [--show | --upgrade | --repin]" >&2; exit 2 ;;
    esac
fi
