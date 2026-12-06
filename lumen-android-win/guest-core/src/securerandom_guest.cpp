// SecureRandom without OpenSSL (replaces mcpelauncher-client/src/jni/securerandom.cpp): the libc's arc4random_buf
#include "jni/securerandom.h"
#include <stdlib.h>

std::shared_ptr<FakeJni::JByteArray> SecureRandom::GenerateRandomBytes(int bytes) {
    auto randomBytes = std::make_shared<FakeJni::JByteArray>(bytes);
    arc4random_buf(randomBytes->getArray(), bytes);
    return randomBytes;
}
