# Maintainer: Mouad <mouadbt@users.noreply.github.com>
pkgname=plainview-git
pkgver=1.0.0
pkgrel=1
pkgdesc="Image viewer: just the picture, on the background of your terminal"
arch=('x86_64' 'aarch64')
url="https://github.com/mouadbt/plainview"
license=('GPL-3.0-or-later')
depends=('gtk3' 'cairo' 'libjpeg-turbo' 'libpng' 'zlib' 'lcms2' 'libwebp' 'libavif' 'libheif'
         'libjxl' 'libtiff' 'librsvg')
makedepends=('git')
optdepends=('imagemagick: rare formats, like PSD, EXR and camera raws')
provides=('plainview')
conflicts=('plainview')
source=("git+$url.git")
sha256sums=('SKIP')

build() {
    make -C "$srcdir/${pkgname%-git}" PREFIX=/usr
}

package() {
    make -C "$srcdir/${pkgname%-git}" PREFIX=/usr DESTDIR="$pkgdir" install
    install -Dm644 -t "$pkgdir/usr/share/licenses/$pkgname" "$srcdir/${pkgname%-git}/LICENSE"
}
