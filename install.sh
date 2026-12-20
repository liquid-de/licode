#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors
#
# Idempotent setup script for Licode's local model prerequisites:
#   - Ollama        (local model runtime, default backend)
#   - Open Terminal (sandboxed terminal & file tool server)
#   - Open WebUI    (optional self-hosted backend)
#
# Never opens a browser window and never duplicates existing installations.

set -euo pipefail

CHECK_ONLY=0
SKIP_OPEN_WEBUI=0

OLLAMA_STATUS="unknown"
OLLAMA_DETAIL=""
OLLAMA_NEEDS_SERVICE=0

OPEN_TERMINAL_STATUS="unknown"
OPEN_TERMINAL_DETAIL=""

OPEN_WEBUI_STATUS="unknown"
OPEN_WEBUI_DETAIL=""

usage() {
    cat <<'EOF'
Usage: ./install.sh [OPTIONS]

Checks and installs local AI prerequisites for Licode (Ollama, Open Terminal,
and optionally Open WebUI). Already-installed or already-running components
are detected and left untouched.

Options:
  --check             Dry-run mode: inspect system status without installing
                      or modifying anything.
  --skip-open-webui   Skip installing Open WebUI if it is not already present
                      (Licode connects directly to Ollama by default).
  -h, --help          Show this help message and exit.
EOF
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --check)
                CHECK_ONLY=1
                ;;
            --skip-open-webui)
                SKIP_OPEN_WEBUI=1
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                printf 'Error: unknown option: %s\n\n' "$1" >&2
                usage >&2
                exit 2
                ;;
        esac
        shift
    done
}

log_info() {
    printf '[licode] %s\n' "$*"
}

log_warn() {
    printf '[licode] Warning: %s\n' "$*" >&2
}

run_privileged() {
    if [[ "${EUID:-$(id -u)}" -eq 0 ]]; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        log_warn "Root privileges are required to run: $*"
        return 1
    fi
}

http_reachable() {
    local url="$1"
    if command -v curl >/dev/null 2>&1; then
        curl -fsS --max-time 2 "$url" >/dev/null 2>&1
        return $?
    fi
    return 1
}

port_listening() {
    local port="$1"
    if command -v ss >/dev/null 2>&1; then
        ss -ltnH 2>/dev/null | awk '{print $4}' | grep -qE "(^|:)${port}$"
        return $?
    elif command -v netstat >/dev/null 2>&1; then
        netstat -ltn 2>/dev/null | awk '{print $4}' | grep -qE "(^|:)${port}$"
        return $?
    fi
    return 1
}

find_open_terminal_bin() {
    if command -v open-terminal >/dev/null 2>&1; then
        command -v open-terminal
        return 0
    fi
    if [[ -x "${HOME}/.local/bin/open-terminal" ]]; then
        printf '%s\n' "${HOME}/.local/bin/open-terminal"
        return 0
    fi
    return 1
}

find_open_webui_bin() {
    if command -v open-webui >/dev/null 2>&1; then
        command -v open-webui
        return 0
    fi
    if [[ -x "${HOME}/.local/bin/open-webui" ]]; then
        printf '%s\n' "${HOME}/.local/bin/open-webui"
        return 0
    fi
    return 1
}

# ---------------------------------------------------------------------------
# 1. Ollama
# ---------------------------------------------------------------------------
check_ollama_running() {
    if http_reachable "http://127.0.0.1:11434/api/version"; then
        return 0
    fi
    if command -v systemctl >/dev/null 2>&1; then
        if systemctl is-active --quiet ollama 2>/dev/null || \
           systemctl --user is-active --quiet ollama 2>/dev/null; then
            return 0
        fi
    fi
    return 1
}

ollama_version_string() {
    local raw="" ver=""
    if command -v ollama >/dev/null 2>&1; then
        raw="$(ollama --version 2>&1 || true)"
        ver="$(printf '%s\n' "$raw" | awk '/version is / {print $NF; exit}' | tr -d '\r')"
    fi
    if [[ -n "$ver" ]]; then
        printf 'v%s' "${ver#v}"
    fi
}

handle_ollama() {
    local bin=""
    if command -v ollama >/dev/null 2>&1; then
        bin="$(command -v ollama)"
    fi

    if [[ -z "$bin" ]]; then
        if [[ "$CHECK_ONLY" -eq 1 ]]; then
            OLLAMA_STATUS="missing"
            if command -v pacman >/dev/null 2>&1; then
                OLLAMA_DETAIL="not installed (would install via pacman -S --needed ollama)"
            else
                OLLAMA_DETAIL="not installed (would install via https://ollama.com/install.sh)"
            fi
            return
        fi

        log_info "Ollama not found. Installing..."
        if command -v pacman >/dev/null 2>&1; then
            run_privileged pacman -S --needed ollama
        elif command -v curl >/dev/null 2>&1; then
            curl -fsSL https://ollama.com/install.sh | sh
        else
            OLLAMA_STATUS="failed"
            OLLAMA_DETAIL="neither pacman nor curl found; install Ollama manually from https://ollama.com"
            log_warn "$OLLAMA_DETAIL"
            return
        fi

        if command -v ollama >/dev/null 2>&1; then
            bin="$(command -v ollama)"
        else
            OLLAMA_STATUS="failed"
            OLLAMA_DETAIL="installation completed but ollama binary was not found on PATH"
            log_warn "$OLLAMA_DETAIL"
            return
        fi
    fi

    local ver
    ver="$(ollama_version_string)"
    local ver_suffix=""
    if [[ -n "$ver" ]]; then
        ver_suffix=" (${ver})"
    fi

    if check_ollama_running; then
        OLLAMA_STATUS="ready"
        OLLAMA_DETAIL="${bin}${ver_suffix}, daemon reachable at http://127.0.0.1:11434"
        return
    fi

    # Installed, but daemon is not currently active/reachable.
    if [[ "$CHECK_ONLY" -eq 1 ]]; then
        OLLAMA_STATUS="installed (stopped)"
        OLLAMA_DETAIL="${bin}${ver_suffix}; enable with: sudo systemctl enable --now ollama.service"
        OLLAMA_NEEDS_SERVICE=1
        return
    fi

    if command -v systemctl >/dev/null 2>&1 && systemctl cat ollama.service >/dev/null 2>&1; then
        log_info "Starting and enabling ollama.service..."
        if run_privileged systemctl enable --now ollama.service; then
            OLLAMA_STATUS="ready"
            OLLAMA_DETAIL="${bin}${ver_suffix}, ollama.service enabled and active"
            return
        fi
    fi

    OLLAMA_STATUS="installed (stopped)"
    OLLAMA_DETAIL="${bin}${ver_suffix}; start with: sudo systemctl enable --now ollama.service (or 'ollama serve')"
    OLLAMA_NEEDS_SERVICE=1
}

# ---------------------------------------------------------------------------
# 2. Open Terminal
# ---------------------------------------------------------------------------
handle_open_terminal() {
    local bin=""
    if bin="$(find_open_terminal_bin)"; then
        local ver=""
        ver="$("$bin" --version 2>/dev/null | head -n1 | tr -d '\r' || true)"
        OPEN_TERMINAL_STATUS="ready"
        if [[ -n "$ver" ]]; then
            OPEN_TERMINAL_DETAIL="${bin} (${ver})"
        else
            OPEN_TERMINAL_DETAIL="${bin}"
        fi
        return
    fi

    if [[ "$CHECK_ONLY" -eq 1 ]]; then
        OPEN_TERMINAL_STATUS="missing"
        if command -v uv >/dev/null 2>&1; then
            OPEN_TERMINAL_DETAIL="not installed (would install via: uv tool install open-terminal)"
        elif command -v pipx >/dev/null 2>&1; then
            OPEN_TERMINAL_DETAIL="not installed (would install via: pipx install open-terminal)"
        elif command -v pip3 >/dev/null 2>&1 || command -v pip >/dev/null 2>&1; then
            OPEN_TERMINAL_DETAIL="not installed (would install via: pip install --user open-terminal)"
        else
            OPEN_TERMINAL_DETAIL="not installed (install uv, pipx, or pip first)"
        fi
        return
    fi

    log_info "Open Terminal not found. Installing..."
    if command -v uv >/dev/null 2>&1; then
        uv tool install open-terminal
    elif command -v pipx >/dev/null 2>&1; then
        pipx install open-terminal
    elif command -v pip3 >/dev/null 2>&1; then
        pip3 install --user open-terminal
    elif command -v pip >/dev/null 2>&1; then
        pip install --user open-terminal
    else
        OPEN_TERMINAL_STATUS="failed"
        OPEN_TERMINAL_DETAIL="no uv, pipx, or pip found; install open-terminal manually"
        log_warn "$OPEN_TERMINAL_DETAIL"
        return
    fi

    if bin="$(find_open_terminal_bin)"; then
        OPEN_TERMINAL_STATUS="installed"
        OPEN_TERMINAL_DETAIL="${bin}"
    else
        OPEN_TERMINAL_STATUS="installed"
        OPEN_TERMINAL_DETAIL="installed (ensure ~/.local/bin is in your PATH)"
    fi
}

# ---------------------------------------------------------------------------
# 3. Open WebUI (optional)
# ---------------------------------------------------------------------------
detect_open_webui_container() {
    local engine=""
    for engine in docker podman; do
        if command -v "$engine" >/dev/null 2>&1; then
            local match=""
            match="$("$engine" ps -a --format '{{.Names}} ({{.Status}})' 2>/dev/null | grep -iE 'open[-_]?webui' | head -n1 || true)"
            if [[ -n "$match" ]]; then
                printf '%s container: %s\n' "$engine" "$match"
                return 0
            fi
        fi
    done
    return 1
}

detect_open_webui_prepared() {
    local found=""

    if found="$(find_open_webui_bin)"; then
        printf 'binary at %s\n' "$found"
        return 0
    fi

    if command -v systemctl >/dev/null 2>&1; then
        if systemctl is-active --quiet open-webui 2>/dev/null; then
            printf 'systemd service open-webui.service (active)\n'
            return 0
        fi
        if systemctl --user is-active --quiet open-webui 2>/dev/null; then
            printf 'user systemd service open-webui.service (active)\n'
            return 0
        fi
    fi

    if found="$(detect_open_webui_container)"; then
        printf '%s\n' "$found"
        return 0
    fi

    local port=""
    for port in 8080 3000; do
        if port_listening "$port" || http_reachable "http://127.0.0.1:${port}"; then
            printf 'service already listening on port %s\n' "$port"
            return 0
        fi
    done

    return 1
}

handle_open_webui() {
    local detected=""
    if detected="$(detect_open_webui_prepared)"; then
        OPEN_WEBUI_STATUS="ready"
        OPEN_WEBUI_DETAIL="${detected} (not modified)"
        return
    fi

    if [[ "$SKIP_OPEN_WEBUI" -eq 1 ]]; then
        OPEN_WEBUI_STATUS="skipped"
        OPEN_WEBUI_DETAIL="skipped via --skip-open-webui (optional; Ollama works directly)"
        return
    fi

    if [[ "$CHECK_ONLY" -eq 1 ]]; then
        OPEN_WEBUI_STATUS="optional (missing)"
        if command -v uv >/dev/null 2>&1; then
            OPEN_WEBUI_DETAIL="not detected (optional; can install via uv tool install open-webui)"
        elif command -v pipx >/dev/null 2>&1; then
            OPEN_WEBUI_DETAIL="not detected (optional; can install via pipx install open-webui)"
        elif command -v docker >/dev/null 2>&1; then
            OPEN_WEBUI_DETAIL="not detected (optional; can install via Docker)"
        else
            OPEN_WEBUI_DETAIL="not detected (optional; Licode connects directly to Ollama)"
        fi
        return
    fi

    if [[ -t 0 ]]; then
        printf '\nOpen WebUI is optional (Licode connects directly to Ollama by default).\n'
        printf 'Install Open WebUI now? [y/N]: '
        local reply=""
        read -r reply || true
        case "$reply" in
            y|Y|yes|YES)
                ;;
            *)
                OPEN_WEBUI_STATUS="skipped"
                OPEN_WEBUI_DETAIL="declined by user (optional; Licode connects directly to Ollama)"
                return
                ;;
        esac
    fi

    log_info "Installing Open WebUI (headless; no browser will be opened)..."
    if command -v uv >/dev/null 2>&1; then
        uv tool install open-webui
        OPEN_WEBUI_STATUS="installed"
        OPEN_WEBUI_DETAIL="installed via uv (start headless with: open-webui serve --port 8080)"
    elif command -v pipx >/dev/null 2>&1; then
        pipx install open-webui
        OPEN_WEBUI_STATUS="installed"
        OPEN_WEBUI_DETAIL="installed via pipx (start headless with: open-webui serve --port 8080)"
    elif command -v docker >/dev/null 2>&1; then
        docker run -d \
            --name open-webui \
            --restart always \
            --add-host=host.docker.internal:host-gateway \
            -p 127.0.0.1:8080:8080 \
            -v open-webui:/app/backend/data \
            ghcr.io/open-webui/open-webui:main >/dev/null
        OPEN_WEBUI_STATUS="installed"
        OPEN_WEBUI_DETAIL="Docker container 'open-webui' running at http://127.0.0.1:8080"
    else
        OPEN_WEBUI_STATUS="skipped"
        OPEN_WEBUI_DETAIL="no uv, pipx, or docker found (optional; Ollama works directly)"
        log_warn "$OPEN_WEBUI_DETAIL"
    fi
}

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
print_summary() {
    printf '\n'
    if [[ "$CHECK_ONLY" -eq 1 ]]; then
        printf 'Licode Prerequisites Check (dry-run — no changes made)\n'
    else
        printf 'Licode Prerequisites Summary\n'
    fi
    printf '%s\n' '------------------------------------------------------------------------------'
    printf '%-16s %-20s %s\n' 'Component' 'Status' 'Details'
    printf '%s\n' '------------------------------------------------------------------------------'
    printf '%-16s %-20s %s\n' 'Ollama' "$OLLAMA_STATUS" "$OLLAMA_DETAIL"
    printf '%-16s %-20s %s\n' 'Open Terminal' "$OPEN_TERMINAL_STATUS" "$OPEN_TERMINAL_DETAIL"
    printf '%-16s %-20s %s\n' 'Open WebUI' "$OPEN_WEBUI_STATUS" "$OPEN_WEBUI_DETAIL"
    printf '%s\n' '------------------------------------------------------------------------------'

    printf '\nNext steps:\n'
    if [[ "$OLLAMA_NEEDS_SERVICE" -eq 1 ]]; then
        printf '  1. Start Ollama: sudo systemctl enable --now ollama.service\n'
        printf '  2. Launch licode-desktop and open Settings -> Models to pull local models\n'
        printf '     (such as Qwen or Gemma) or configure your Gemini API key.\n'
        printf '  3. Run "licode doctor" to verify all runtimes from the CLI.\n'
    else
        printf '  1. Launch licode-desktop and open Settings -> Models to pull local models\n'
        printf '     (such as Qwen or Gemma) or configure your Gemini API key.\n'
        printf '  2. Run "licode doctor" to verify all runtimes from the CLI.\n'
    fi
}

main() {
    parse_args "$@"
    handle_ollama
    handle_open_terminal
    handle_open_webui
    print_summary
}

main "$@"
