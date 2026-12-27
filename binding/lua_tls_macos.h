#pragma once

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/SecureTransport.h>
#include <Security/Security.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

namespace bee::lua_tls {
    static void check(lua_State* L, const char* api, OSStatus status) {
        if (status != noErr)
            luaL_error(L, "%s failed: %d", api, static_cast<int>(status));
    }

    static OSStatus import_pem(SecKeychainRef keychain, const char* path, SecExternalItemType type, CFArrayRef* items) {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return errSecIO;
        const std::string pem(std::istreambuf_iterator<char> { file }, {});
        auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(pem.data()), pem.size());
        if (!data)
            return errSecAllocate;
        SecExternalFormat format = kSecFormatPEMSequence;
        auto status              = SecItemImport(data, nullptr, &format, &type, 0, nullptr, keychain, items);
        CFRelease(data);
        return status;
    }

    // SecureTransport requires a SecIdentity. Keep the imported key out of the user's login keychain.
    struct identity {
        SecKeychainRef keychain = nullptr;
        CFMutableArrayRef chain = nullptr;
        char dir[64]            = "/tmp/bee-tls-XXXXXX";

        ~identity() {
            if (chain)
                CFRelease(chain);
            if (keychain) {
                SecKeychainDelete(keychain);
                CFRelease(keychain);
            }
            if (created)
                rmdir(dir);
        }

        bool created = false;
        OSStatus load(const char* cert, const char* key) {
            UInt8 password[32];
            auto status = SecRandomCopyBytes(kSecRandomDefault, sizeof(password), password);
            if (status != errSecSuccess)
                return status;
            if (!mkdtemp(dir))
                return errSecIO;
            created = true;
            char path[96];
            std::snprintf(path, sizeof(path), "%s/server.keychain", dir);
            status = SecKeychainCreate(path, sizeof(password), password, false, nullptr, &keychain);
            if (status != noErr)
                return status;
            status = import_pem(keychain, key, kSecItemTypePrivateKey, nullptr);
            if (status != noErr)
                return status;
            CFArrayRef certs = nullptr;
            status           = import_pem(keychain, cert, kSecItemTypeCertificate, &certs);
            if (status == noErr) {
                if (certs && CFArrayGetCount(certs)) {
                    auto leaf         = static_cast<SecCertificateRef>(const_cast<void*>(CFArrayGetValueAtIndex(certs, 0)));
                    SecIdentityRef id = nullptr;
                    status            = SecIdentityCreateWithCertificate(keychain, leaf, &id);
                    if (status == noErr) {
                        chain = CFArrayCreateMutableCopy(nullptr, 0, certs);
                        if (chain)
                            CFArraySetValueAtIndex(chain, 0, id);
                        else
                            status = errSecAllocate;
                        CFRelease(id);
                    }
                } else {
                    status = errSecDecode;
                }
            }
            if (certs)
                CFRelease(certs);
            return status;
        }
    };

    struct context {
        identity* cert = nullptr;

        ~context() {
            delete cert;
        }

        void init(lua_State*) {}

        void set_cert(lua_State* L, const char* certfile, const char* keyfile) {
            auto* next        = new identity;
            const auto status = next->load(certfile, keyfile);
            if (status != noErr) {
                delete next;
                check(L, "Import TLS identity", status);
            }
            delete cert;
            cert = next;
        }
    };

    struct session {
        SSLContextRef ssl = nullptr;
        std::string input, output;
        size_t offset = 0;
        bool finished = false;
        bool eof      = false;

        ~session() {
            close();
        }

        bool closed() const {
            return !ssl;
        }

        void close() {
            if (ssl) {
                CFRelease(ssl);
                ssl = nullptr;
            }
            std::string {}.swap(input);
            std::string {}.swap(output);
        }

        static OSStatus receive(SSLConnectionRef conn, void* data, size_t* size) {
            auto& s                = *static_cast<session*>(const_cast<void*>(conn));
            const size_t requested = *size;
            *size                  = std::min(requested, s.input.size() - s.offset);
            std::memcpy(data, s.input.data() + s.offset, *size);
            s.offset += *size;
            return *size == requested ? noErr : errSSLWouldBlock;
        }

        static OSStatus send(SSLConnectionRef conn, const void* data, size_t* size) {
            auto& s = *static_cast<session*>(const_cast<void*>(conn));
            s.output.append(static_cast<const char*>(data), *size);
            return noErr;
        }

        void init(lua_State* L, context& ctx, bool server, const char* host) {
            ssl = SSLCreateContext(nullptr, server ? kSSLServerSide : kSSLClientSide, kSSLStreamType);
            if (!ssl)
                luaL_error(L, "SSLCreateContext failed");
            check(L, "SSLSetIOFuncs", SSLSetIOFuncs(ssl, receive, send));
            check(L, "SSLSetConnection", SSLSetConnection(ssl, this));
            check(L, "SSLSetProtocolVersionMin", SSLSetProtocolVersionMin(ssl, kTLSProtocol12));
            if (server) {
                luaL_argcheck(L, ctx.cert, 2, "missing server certificate");
                check(L, "SSLSetCertificate", SSLSetCertificate(ssl, ctx.cert->chain));
            } else if (host) {
                check(L, "SSLSetPeerDomainName", SSLSetPeerDomainName(ssl, host, std::strlen(host)));
            }
        }

        void feed(std::string_view data) {
            input.erase(0, offset);
            offset = 0;
            if (!data.empty())
                input.append(data);
        }

        int flush(lua_State* L) {
            if (output.empty())
                return 0;
            lua_pushlstring(L, output.data(), output.size());
            output.clear();
            return 1;
        }

        int handshake(lua_State* L, std::string_view data) {
            feed(data);
            const auto status = SSLHandshake(ssl);
            if (status != errSSLWouldBlock)
                check(L, "SSLHandshake", status);
            finished = status == noErr;
            return flush(L);
        }

        int read(lua_State* L, std::string_view data) {
            feed(data);
            luaL_Buffer b;
            luaL_buffinit(L, &b);
            for (;;) {
                size_t n          = 0;
                const auto status = SSLRead(ssl, luaL_prepbuffer(&b), LUAL_BUFFERSIZE, &n);
                luaL_addsize(&b, n);
                if (status == errSSLClosedGraceful) {
                    eof = true;
                    break;
                }
                if (status == errSSLWouldBlock)
                    break;
                check(L, "SSLRead", status);
                if (!n)
                    break;
            }
            luaL_pushresult(&b);
            return 1;
        }

        int write(lua_State* L, std::string_view data) {
            size_t n = 0;
            check(L, "SSLWrite", SSLWrite(ssl, data.data(), data.size(), &n));
            if (n != data.size())
                return luaL_error(L, "Incomplete TLS write");
            return flush(L);
        }
    };
}

#pragma clang diagnostic pop
