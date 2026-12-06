#!/usr/bin/env bash
set -Eeuo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
PROJECT=$REPO_ROOT
KEYS=$PROJECT/system/keys
mkdir -p "$KEYS" "$WORK_DIR"
WORK=$(mktemp -d "$WORK_DIR/rauc-pki.XXXXXX")
trap 'find "$WORK" -maxdepth 1 -type f -print -delete; rmdir "$WORK"' EXIT
ca_cert="$KEYS/rauc-ca.cert.pem"
ca_key="$KEYS/rauc-ca.key.pem"
cert="$KEYS/rauc-release.cert.pem"
key=${RAUC_SIGNING_KEY:-$KEYS/rauc-release.key.pem}
cert=${RAUC_SIGNING_CERT:-$cert}
# CI needs only a public CA, public release certificate and ephemeral signer.
# Never generate a replacement trust anchor when a public certificate exists.
if [[ -s $ca_cert && -s $cert && -s $key ]]; then
    openssl verify -CAfile "$ca_cert" -purpose any "$cert"
    openssl pkey -in "$key" -pubout -out "$WORK/key-public.pem"
    openssl x509 -in "$cert" -pubkey -noout > "$WORK/cert-public.pem"
    cmp "$WORK/key-public.pem" "$WORK/cert-public.pem"
    chmod 0600 "$key"
    exit 0
fi
[[ ${CI:-false} != true ]] || {
    echo "CI requires an existing CA certificate, release certificate and RAUC_SIGNING_KEY." >&2
    exit 1
}
for identity in ca release; do
    identity_cert="$KEYS/rauc-$identity.cert.pem"
    identity_key="$KEYS/rauc-$identity.key.pem"
    [[ ! -L $identity_cert && ! -L $identity_key ]]
    if [[ -e $identity_cert && ! -e $identity_key ]]; then
        echo "Restore matching key: $identity_key" >&2
        exit 1
    fi
done
if [[ ! -e $ca_key ]]; then
    (umask 077; openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out "$ca_key")
fi
if [[ ! -e $ca_cert ]]; then
    openssl req -new -x509 -sha256 -days 3650 -key "$ca_key" -out "$ca_cert" \
        -subj '/O=Sogou E1/CN=Sogou E1 RAUC Root CA' \
        -addext 'basicConstraints=critical,CA:TRUE' \
        -addext 'keyUsage=critical,keyCertSign,cRLSign' \
        -addext 'subjectKeyIdentifier=hash' \
        -addext 'authorityKeyIdentifier=keyid:always,issuer'
fi
if [[ ! -e $key ]]; then
    (umask 077; openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out "$key")
fi
if [[ ! -e $cert ]]; then
    openssl req -new -sha256 -key "$key" -out "$WORK/rauc-release.csr.pem" \
        -subj '/O=Sogou E1/CN=Sogou E1 RAUC Release Signer'
    printf '%s\n' '[v3_release]' 'basicConstraints=critical,CA:FALSE' \
        'subjectKeyIdentifier=hash' 'authorityKeyIdentifier=keyid:always,issuer' \
        'keyUsage=critical,digitalSignature' 'extendedKeyUsage=critical,codeSigning' \
        > "$WORK/rauc-release-extensions.conf"
    openssl x509 -req -sha256 -days 3650 -in "$WORK/rauc-release.csr.pem" \
        -CA "$ca_cert" -CAkey "$ca_key" -set_serial "0x$(openssl rand -hex 16)" \
        -extfile "$WORK/rauc-release-extensions.conf" -extensions v3_release -out "$cert"
fi
chmod 0600 "$ca_key" "$key"
chmod 0644 "$ca_cert" "$cert"
openssl verify -check_ss_sig -CAfile "$ca_cert" "$ca_cert"
openssl verify -CAfile "$ca_cert" -purpose any "$cert"
openssl x509 -in "$cert" -noout -text > "$WORK/certificate.txt"
grep -F 'Code Signing' "$WORK/certificate.txt"
grep -F 'CA:FALSE' "$WORK/certificate.txt"
for identity in ca release; do
    openssl pkey -in "$KEYS/rauc-$identity.key.pem" -pubout -out "$WORK/key-public.pem"
    openssl x509 -in "$KEYS/rauc-$identity.cert.pem" -pubkey -noout > "$WORK/cert-public.pem"
    cmp "$WORK/key-public.pem" "$WORK/cert-public.pem"
done
