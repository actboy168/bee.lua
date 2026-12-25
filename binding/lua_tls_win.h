#pragma once

#define SECURITY_WIN32
#include <bee/lua/error.h>
#include <ncrypt.h>
#include <schannel.h>
#include <security.h>
#include <wincrypt.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace bee::lua_tls {
    static int fail(lua_State* L, const char* api, SECURITY_STATUS code) {
        lua::push_sys_error(L, api, code);
        return lua_error(L);
    }

    static bool read_pem(const char* path, std::vector<BYTE>& der) {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;
        std::string pem(std::istreambuf_iterator<char> { file }, {});
        DWORD len = 0;
        if (!CryptStringToBinaryA(pem.c_str(), 0, CRYPT_STRING_BASE64HEADER, nullptr, &len, nullptr, nullptr))
            return false;
        der.resize(len);
        return CryptStringToBinaryA(pem.c_str(), 0, CRYPT_STRING_BASE64HEADER, der.data(), &len, nullptr, nullptr);
    }

    static SECURITY_STATUS import_key(NCRYPT_PROV_HANDLE provider, NCRYPT_KEY_HANDLE* key, BYTE* der, DWORD len) {
        auto status = NCryptImportKey(provider, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, nullptr, key, der, len, 0);
        if (status == ERROR_SUCCESS)
            return status;
        // An RSA PRIVATE KEY PEM contains PKCS#1 instead of PKCS#8.
        BYTE* blob = nullptr;
        DWORD size = 0;
        if (!CryptDecodeObjectEx(X509_ASN_ENCODING, CNG_RSA_PRIVATE_KEY_BLOB, der, len, CRYPT_DECODE_ALLOC_FLAG, nullptr, &blob, &size))
            return status;
        const auto type = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob)->Magic == BCRYPT_RSAFULLPRIVATE_MAGIC
                              ? BCRYPT_RSAFULLPRIVATE_BLOB
                              : BCRYPT_RSAPRIVATE_BLOB;
        status          = NCryptImportKey(provider, 0, type, nullptr, key, blob, size, 0);
        LocalFree(blob);
        return status;
    }

    static SECURITY_STATUS load_cert(const char* certfile, const char* keyfile, PCCERT_CONTEXT& result) {
        std::vector<BYTE> cert, key;
        if (!read_pem(certfile, cert) || !read_pem(keyfile, key))
            return SEC_E_UNKNOWN_CREDENTIALS;
        NCRYPT_PROV_HANDLE provider;
        auto status = NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0);
        if (status != ERROR_SUCCESS)
            return status;
        NCRYPT_KEY_HANDLE handle;
        status = import_key(provider, &handle, key.data(), static_cast<DWORD>(key.size()));
        NCryptFreeObject(provider);
        if (status != ERROR_SUCCESS)
            return status;
        auto c = CertCreateCertificateContext(X509_ASN_ENCODING, cert.data(), static_cast<DWORD>(cert.size()));
        // The certificate takes ownership of the key.
        if (!c || !CertSetCertificateContextProperty(c, CERT_NCRYPT_KEY_HANDLE_PROP_ID, 0, &handle)) {
            status = GetLastError();
            NCryptFreeObject(handle);
            if (c)
                CertFreeCertificateContext(c);
            return status;
        }
        result = c;
        return SEC_E_OK;
    }

    struct context {
        CredHandle client;
        PCCERT_CONTEXT cert = nullptr;

        context() {
            SecInvalidateHandle(&client);
        }

        ~context() {
            if (SecIsValidHandle(&client))
                FreeCredentialsHandle(&client);
            if (cert)
                CertFreeCertificateContext(cert);
        }

        static void acquire(lua_State* L, CredHandle& handle, PCCERT_CONTEXT cert) {
            SCHANNEL_CRED cred {};
            cred.dwVersion = SCHANNEL_CRED_VERSION;
            if (cert) {
                cred.cCreds                = 1;
                cred.paCred                = &cert;
                cred.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER;
#ifdef SP_PROT_TLS1_3_SERVER
                cred.grbitEnabledProtocols |= SP_PROT_TLS1_3_SERVER;
#endif
            } else {
                cred.dwFlags               = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO;
                cred.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
#ifdef SP_PROT_TLS1_3_CLIENT
                cred.grbitEnabledProtocols |= SP_PROT_TLS1_3_CLIENT;
#endif
            }
            const auto status = AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), cert ? SECPKG_CRED_INBOUND : SECPKG_CRED_OUTBOUND, nullptr, &cred, nullptr, nullptr, &handle, nullptr);
            if (status != SEC_E_OK)
                fail(L, "AcquireCredentialsHandle", status);
        }

        void init(lua_State*) {}

        void set_cert(lua_State* L, const char* certfile, const char* keyfile) {
            PCCERT_CONTEXT c;
            const auto status = load_cert(certfile, keyfile, c);
            if (status != SEC_E_OK)
                fail(L, "Cannot load TLS certificate or private key", status);
            if (cert)
                CertFreeCertificateContext(cert);
            cert = c;
        }
    };

    struct session {
        CredHandle inbound;
        CredHandle* credentials = nullptr;
        CtxtHandle handle;
        SecPkgContext_StreamSizes sizes {};
        wchar_t hostname[256] {};
        std::string input;
        bool finished = false;

        session() {
            SecInvalidateHandle(&inbound);
            SecInvalidateHandle(&handle);
        }

        ~session() {
            close();
        }

        bool closed() const {
            return credentials == nullptr;
        }

        void close() {
            if (SecIsValidHandle(&handle)) {
                DeleteSecurityContext(&handle);
                SecInvalidateHandle(&handle);
            }
            if (SecIsValidHandle(&inbound)) {
                FreeCredentialsHandle(&inbound);
                SecInvalidateHandle(&inbound);
            }
            credentials = nullptr;
            std::string {}.swap(input);
        }

        void init(lua_State* L, context& ctx, bool server, const char* host) {
            if (server) {
                luaL_argcheck(L, ctx.cert, 2, "missing server certificate");
                context::acquire(L, inbound, ctx.cert);
                credentials = &inbound;
            } else {
                if (host && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host, -1, hostname, 256))
                    luaL_argerror(L, 3, "invalid hostname");
                if (!SecIsValidHandle(&ctx.client))
                    context::acquire(L, ctx.client, nullptr);
                credentials = &ctx.client;
            }
        }

        void append(lua_State* L, std::string_view data) {
            if (data.size() > ULONG_MAX - input.size())
                luaL_error(L, "TLS input too large");
            if (!data.empty())
                input.append(data);
        }

        int handshake(lua_State* L, std::string_view data) {
            append(L, data);
            SecBuffer in[] = {
                { static_cast<ULONG>(input.size()), SECBUFFER_TOKEN, input.data() },
                { 0, SECBUFFER_EMPTY, nullptr },
            };
            SecBufferDesc src { SECBUFFER_VERSION, 2, in };
            SecBuffer out { 0, SECBUFFER_TOKEN, nullptr };
            SecBufferDesc dst { SECBUFFER_VERSION, 1, &out };
            auto* prev  = SecIsValidHandle(&handle) ? &handle : nullptr;
            ULONG attrs = 0;
            SECURITY_STATUS status;
            const bool server = credentials == &inbound;
            if (server) {
                constexpr ULONG flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY | ASC_REQ_EXTENDED_ERROR | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM;
                status                = AcceptSecurityContext(credentials, prev, &src, flags, SECURITY_NATIVE_DREP, &handle, &dst, &attrs, nullptr);
            } else {
                constexpr ULONG flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;
                status                = InitializeSecurityContextW(credentials, prev, hostname, flags, 0, SECURITY_NATIVE_DREP, prev ? &src : nullptr, 0, &handle, &dst, &attrs, nullptr);
            }
            if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED) {
                if (out.pvBuffer)
                    FreeContextBuffer(out.pvBuffer);
                if (status == SEC_E_INCOMPLETE_MESSAGE)
                    return 0;
                return fail(L, server ? "AcceptSecurityContext" : "InitializeSecurityContext", status);
            }
            if (prev || server) {
                const size_t extra = in[1].BufferType == SECBUFFER_EXTRA ? in[1].cbBuffer : 0;
                input.erase(0, input.size() - extra);
            }
            finished = status == SEC_E_OK;
            if (out.cbBuffer)
                lua_pushlstring(L, static_cast<const char*>(out.pvBuffer), out.cbBuffer);
            if (out.pvBuffer)
                FreeContextBuffer(out.pvBuffer);
            if (finished) {
                status = QueryContextAttributesW(&handle, SECPKG_ATTR_STREAM_SIZES, &sizes);
                if (status != SEC_E_OK)
                    return fail(L, "QueryContextAttributes", status);
            }
            return out.cbBuffer ? 1 : 0;
        }

        int read(lua_State* L, std::string_view data) {
            append(L, data);
            luaL_Buffer b;
            luaL_buffinit(L, &b);
            size_t offset = 0;
            while (offset < input.size()) {
                SecBuffer bufs[4] = {
                    { static_cast<ULONG>(input.size() - offset), SECBUFFER_DATA, input.data() + offset },
                };
                SecBufferDesc desc { SECBUFFER_VERSION, 4, bufs };
                const auto status = DecryptMessage(&handle, &desc, 0, nullptr);
                if (status == SEC_E_INCOMPLETE_MESSAGE)
                    break;
                if (status == SEC_I_CONTEXT_EXPIRED) {
                    offset = input.size();
                    break;
                }
                if (status != SEC_E_OK)
                    return fail(L, "DecryptMessage", status);
                offset = input.size();
                for (const auto& buf : bufs) {
                    if (buf.BufferType == SECBUFFER_DATA && buf.cbBuffer)
                        luaL_addlstring(&b, static_cast<const char*>(buf.pvBuffer), buf.cbBuffer);
                    if (buf.BufferType == SECBUFFER_EXTRA)
                        offset -= buf.cbBuffer;
                }
            }
            input.erase(0, offset);
            luaL_pushresult(&b);
            return 1;
        }

        int write(lua_State* L, std::string_view data) {
            luaL_Buffer b;
            luaL_buffinit(L, &b);
            while (!data.empty()) {
                const ULONG n    = static_cast<ULONG>((std::min<size_t>)(data.size(), sizes.cbMaximumMessage));
                auto* p          = luaL_prepbuffsize(&b, sizes.cbHeader + n + sizes.cbTrailer);
                SecBuffer bufs[] = {
                    { sizes.cbHeader, SECBUFFER_STREAM_HEADER, p },
                    { n, SECBUFFER_DATA, p + sizes.cbHeader },
                    { sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, p + sizes.cbHeader + n },
                    { 0, SECBUFFER_EMPTY, nullptr },
                };
                std::memcpy(bufs[1].pvBuffer, data.data(), n);
                SecBufferDesc desc { SECBUFFER_VERSION, 4, bufs };
                const auto status = EncryptMessage(&handle, 0, &desc, 0);
                if (status != SEC_E_OK)
                    return fail(L, "EncryptMessage", status);
                luaL_addsize(&b, bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer);
                data.remove_prefix(n);
            }
            luaL_pushresult(&b);
            return 1;
        }
    };
}
