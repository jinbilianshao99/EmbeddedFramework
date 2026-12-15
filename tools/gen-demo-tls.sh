#!/bin/sh
# 职责：仅给本机双向 TLS 演示生成短期证书和角色清单。新目录不可覆盖，不写系统信任库。
set -eu
umask 077
if [ "$#" != 1 ]; then
    echo "usage: $0 NEW_PRIVATE_DIRECTORY" >&2
    exit 2
fi
mkdir -m 700 -- "$1"
cd -P -- "$1"
# 显式声明密钥标识，不依赖不同版本 openssl.cnf 的自动扩展。
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -noenc -sha256 \
    -days 7 -subj '/CN=Embedded Framework Local Simulation CA' \
    -keyout ca.key -out ca.crt -addext basicConstraints=critical,CA:true,pathlen:0 \
    -addext keyUsage=critical,keyCertSign,cRLSign \
    -addext subjectKeyIdentifier=hash
echo '# SHA256(DER), stable-operator, role (space separated)' > acl.txt
# 服务证书只允许回环 IP；客户端按证书摘要映射稳定角色，不能用显示名代替。
serial=100
for name in server observer maintainer admin; do
    serial=$((serial+1))
    openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -noenc \
        -keyout "$name.key" -out "$name.csr" -subj "/CN=Simulation $name"
    {
        echo 'basicConstraints=critical,CA:false'
        echo 'keyUsage=critical,digitalSignature'
        echo 'subjectKeyIdentifier=hash'
        echo 'authorityKeyIdentifier=keyid:always,issuer'
        if [ "$name" = server ]; then
            echo 'extendedKeyUsage=serverAuth'
            echo 'subjectAltName=IP:127.0.0.1'
        else
            echo 'extendedKeyUsage=clientAuth'
        fi
    } > profile.cnf
    openssl x509 -req -in "$name.csr" -out "$name.crt" -sha256 -days 3 \
        -CA ca.crt -CAkey ca.key -set_serial "$serial" -extfile profile.cnf
    if [ "$name" != server ]; then
        openssl x509 -in "$name.crt" -outform DER -out client.der
        fp=$(openssl dgst -sha256 -r client.der)
        printf '%s %s %s\n' "${fp%% *}" "demo-$name" "$name" >> acl.txt
    fi
    unlink "$name.csr"
done
unlink client.der
unlink profile.cnf
# 签发完毕即移除演示 CA 私钥；剩余个人私钥仍须妥善保管。
unlink ca.key
echo 'Local-only mTLS material ready. Keep private; expires after 3 days.'
