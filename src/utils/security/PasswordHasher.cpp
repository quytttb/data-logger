#include "PasswordHasher.h"

#include <QRandomGenerator>
#include <QStringList>

#include <openssl/evp.h>

#include <climits>

namespace PasswordHasher {

namespace {

constexpr char kAlgorithm[] = "pbkdf2-sha256";
constexpr char kSeparator = '$';
// Chặn chuỗi băm bị sửa trong DB làm treo thiết bị (DoS khi đăng nhập).
constexpr int kMaxIterations = 10'000'000;

QByteArray randomSalt(int bytes)
{
    QByteArray salt(bytes, Qt::Uninitialized);
    QRandomGenerator *gen = QRandomGenerator::system();
    for (int i = 0; i < bytes;) {
        const quint32 value = gen->generate();
        for (int j = 0; j < 4 && i < bytes; ++j, ++i)
            salt[i] = char((value >> (8 * j)) & 0xFF);
    }
    return salt;
}

bool constantTimeEquals(const QByteArray &a, const QByteArray &b)
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a.at(i)) ^ static_cast<unsigned char>(b.at(i));
    return diff == 0;
}

QByteArray normalizedPassword(const QString &password)
{
    // NFC để cùng một mật khẩu gõ trên bàn phím khác nhau vẫn băm giống nhau.
    return password.normalized(QString::NormalizationForm_C).toUtf8();
}

} // namespace

QByteArray deriveKey(const QByteArray &password, const QByteArray &salt,
                     int iterations, int keyBytes)
{
    if (password.isEmpty() || salt.isEmpty() || iterations < 1 || keyBytes < 1)
        return {};
    if (password.size() > INT_MAX || salt.size() > INT_MAX)
        return {};

    // Dùng PBKDF2 tối ưu của OpenSSL (đã link sẵn cho Crypto). Vòng lặp thuần
    // Qt trước đây tạo mới HMAC mỗi vòng, mất vài giây trên Pi 3 (CPU không có
    // extension SHA-256) trong khi OpenSSL chỉ ~2 s cho 600k vòng.
    QByteArray derived(keyBytes, Qt::Uninitialized);
    const int ok = PKCS5_PBKDF2_HMAC(password.constData(), password.size(),
                                     reinterpret_cast<const unsigned char *>(salt.constData()),
                                     salt.size(), iterations, EVP_sha256(), keyBytes,
                                     reinterpret_cast<unsigned char *>(derived.data()));
    if (ok != 1)
        return {};
    return derived;
}

QString hash(const QString &password, const Params &params)
{
    if (password.isEmpty() || params.iterations < 1 || params.saltBytes < 8
        || params.keyBytes < 16 || params.iterations > kMaxIterations) {
        return {};
    }

    const QByteArray salt = randomSalt(params.saltBytes);
    QByteArray raw = normalizedPassword(password);
    const QByteArray key = deriveKey(raw, salt, params.iterations, params.keyBytes);
    raw.fill('\0');  // hạn chế plaintext nằm lâu trong bộ nhớ

    if (key.isEmpty())
        return {};

    return QStringLiteral("%1$%2$%3$%4")
        .arg(QString::fromLatin1(kAlgorithm),
             QString::number(params.iterations),
             QString::fromLatin1(salt.toBase64()),
             QString::fromLatin1(key.toBase64()));
}

bool verify(const QString &password, const QString &encoded, bool *needsRehash)
{
    if (needsRehash)
        *needsRehash = false;
    if (password.isEmpty() || encoded.isEmpty())
        return false;

    const QStringList parts = encoded.split(QLatin1Char(kSeparator));
    if (parts.size() != 4 || parts.at(0) != QLatin1String(kAlgorithm))
        return false;

    bool ok = false;
    const int iterations = parts.at(1).toInt(&ok);
    if (!ok || iterations < 1 || iterations > kMaxIterations)
        return false;

    const QByteArray salt = QByteArray::fromBase64(parts.at(2).toLatin1());
    const QByteArray expected = QByteArray::fromBase64(parts.at(3).toLatin1());
    if (salt.isEmpty() || expected.isEmpty() || expected.size() < 16)
        return false;

    QByteArray raw = normalizedPassword(password);
    const QByteArray actual = deriveKey(raw, salt, iterations, expected.size());
    raw.fill('\0');

    if (!constantTimeEquals(actual, expected))
        return false;

    if (needsRehash) {
        const Params current;
        *needsRehash = iterations < current.iterations
                    || salt.size() < current.saltBytes
                    || expected.size() < current.keyBytes;
    }
    return true;
}

} // namespace PasswordHasher
