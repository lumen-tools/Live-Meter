#!/bin/sh
# Builds "Live Meter Setup.exe" (Windows, installs with UIAccess: the overlay above fullscreen games).
# Needs build.sh first, plus openssl, osslsigncode and nsis (Ubuntu: apt install openssl osslsigncode nsis).
# Every build makes its own signing certificate and deletes its private key right after signing; only the public
# certificate goes into the setup, which adds it to the trusted certificates. The certificate is marked as no CA
# (basicConstraints CA:FALSE): openssl makes a CA certificate by default, and Windows rejects a CA certificate as the
# signer of a program ("basic constraint extension not observed"), so it refused UIAccess.
set -e
cd "$(dirname "$0")"
VERSION=$(cat VERSION)
rm -rf build/setup && mkdir -p build/setup
KEYDIR=$(mktemp -d)
openssl req -x509 -newkey rsa:3072 -nodes -days 7300 -subj "/CN=Live Meter local signing (lumen-tools)" \
  -addext "basicConstraints=critical,CA:FALSE" \
  -addext "extendedKeyUsage=codeSigning" -addext "keyUsage=digitalSignature" \
  -keyout "$KEYDIR/key.pem" -out "$KEYDIR/cert.pem" 2>/dev/null
openssl x509 -in "$KEYDIR/cert.pem" -outform der -out build/setup/Live-Meter-signing.cer
for f in "Live Meter.exe" LiveMeterUIAccess.exe; do
  osslsigncode sign -certs "$KEYDIR/cert.pem" -key "$KEYDIR/key.pem" -h sha256 -n "Live Meter" \
    -in "build/$f" -out "build/setup/$f" >/dev/null
done
rm -rf "$KEYDIR"
makensis -V2 -DVERSION="$VERSION" installer/setup.nsi
echo "Built build/Live Meter Setup.exe ($VERSION)"
