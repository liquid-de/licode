# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors
# Build the package from this checkout with makepkg.
pkgname=licode
pkgver=0.1.0
pkgrel=1
pkgdesc='Coding-agent client for the Liquid Desktop Environment'
arch=('x86_64')
url='https://github.com/liquid-de/licode'
license=('GPL-3.0-or-later')
depends=('qt6-base' 'electron44' 'whisper-cpp' 'ffmpeg')
makedepends=('cmake' 'extra-cmake-modules' 'ninja' 'nodejs' 'npm')
optdepends=(
    'ollama: run local AI models such as Qwen and Gemma offline'
    'open-terminal: sandboxed local terminal and file tool server for local/API models'
    'open-webui: optional self-hosted model backend'
)

build() {
    cmake -S "$startdir" -B "$srcdir/build" -G Ninja \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DLICODE_ELECTRON=/usr/bin/electron44 \
        -DBUILD_TESTING=OFF
    cmake --build "$srcdir/build"
}

package() {
    DESTDIR="$pkgdir" cmake --install "$srcdir/build"
}
