/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "config.h"
#include "apicredentials.h"

#include <algorithm>
#include <mutex>

#include <openssl/evp.h>

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QCryptographicHash>

#include "core/logging.h"
#include "credentialsutils.h"

#ifndef API_CREDENTIALS_ENCRYPTION_KEY
#  define API_CREDENTIALS_ENCRYPTION_KEY ""
#endif

namespace Utilities {

namespace {

constexpr char kEncryptedApiCredentialPrefix[] = "ENC:";

QByteArray DecryptAes256Cbc(const QByteArray &key, const QByteArray &iv, const QByteArray &ciphertext) {

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return QByteArray();

  QByteArray plaintext(ciphertext.size() + EVP_MAX_BLOCK_LENGTH, '\0');
  int len = 0;
  int plaintext_len = 0;
  bool success = EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), nullptr, reinterpret_cast<const unsigned char*>(key.constData()), reinterpret_cast<const unsigned char*>(iv.constData())) == 1;
  if (success) {
    success = EVP_DecryptUpdate(ctx, reinterpret_cast<unsigned char*>(plaintext.data()), &len, reinterpret_cast<const unsigned char*>(ciphertext.constData()), ciphertext.size()) == 1;
    plaintext_len = len;
  }

  if (success) {
    success = EVP_DecryptFinal_ex(ctx, reinterpret_cast<unsigned char*>(plaintext.data()) + plaintext_len, &len) == 1;
    plaintext_len += len;
  }

  EVP_CIPHER_CTX_free(ctx);

  if (!success) return QByteArray();

  plaintext.resize(plaintext_len);

  return plaintext;

}

}  // namespace

QString MaybeDecryptApiCredential(const QString &value) {

  if (!value.startsWith(QLatin1String(kEncryptedApiCredentialPrefix))) {
    return value;
  }

  static const QByteArray ApiCredentialsEncryptionKey = QByteArrayLiteral(API_CREDENTIALS_ENCRYPTION_KEY);
  if (ApiCredentialsEncryptionKey.isEmpty()) {
    // Without the key, all encrypted API credentials fail, and they can be read for every request, so this is only logged once.
    static std::once_flag missing_key_logged;
    std::call_once(missing_key_logged, []() { qLog(Error) << "Cannot decrypt API credential: Strawberry was built with encrypted API credentials, but without API_CREDENTIALS_ENCRYPTION_KEY."; });
    return QString();
  }

  return DecryptApiCredential(value, ApiCredentialsEncryptionKey);

}

// Returns the API credential decrypted with the key from the passphrase, or an empty string when it can't be decrypted, like with another key than the one it was encrypted with.
QString DecryptApiCredential(const QString &value, const QByteArray &passphrase) {

  if (!value.startsWith(QLatin1String(kEncryptedApiCredentialPrefix))) {
    qLog(Error) << "Cannot decrypt API credential: malformed encrypted value.";
    return QString();
  }

  const QStringList parts = value.mid(static_cast<int>(qstrlen(kEncryptedApiCredentialPrefix))).split(u':');
  if (parts.size() != 2) {
    qLog(Error) << "Cannot decrypt API credential: malformed encrypted value.";
    return QString();
  }

  const QByteArray iv = QByteArray::fromHex(parts.at(0).toLatin1());
  const QByteArray ciphertext = QByteArray::fromBase64(parts.at(1).toLatin1());
  if (iv.size() != EVP_CIPHER_iv_length(EVP_aes_256_cbc()) || ciphertext.isEmpty()) {
    qLog(Error) << "Cannot decrypt API credential: malformed encrypted value.";
    return QString();
  }

  const QByteArray key = QCryptographicHash::hash(passphrase, QCryptographicHash::Sha256);
  const QByteArray plaintext = DecryptAes256Cbc(key, iv, ciphertext);
  // With another key, the padding is wrong about 255 times in 256, the other times the text is random bytes, and the API credentials are printable ASCII, so text which isn't is from another key.
  const bool printable_ascii = std::all_of(plaintext.cbegin(), plaintext.cend(), [](const char c) { return c >= 0x20 && c <= 0x7E; });
  if (plaintext.isEmpty() || !printable_ascii) {
    qLog(Error) << "Failed to decrypt API credential - check that API_CREDENTIALS_ENCRYPTION_KEY matches the key it was encrypted with.";
    return QString();
  }

  return QString::fromUtf8(plaintext);

}

}  // namespace Utilities
