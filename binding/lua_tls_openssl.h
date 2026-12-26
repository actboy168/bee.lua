#pragma once

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <climits>

namespace bee::lua_tls {
    static int fail(lua_State* L, const char* api) {
        const char* reason = ERR_reason_error_string(ERR_get_error());
        return luaL_error(L, "%s failed: %s", api, reason ? reason : "unknown error");
    }

    struct context {
        SSL_CTX* ctx = nullptr;

        ~context() {
            SSL_CTX_free(ctx);
        }

        void init(lua_State* L) {
            ctx = SSL_CTX_new(TLS_method());
            if (!ctx)
                fail(L, "SSL_CTX_new");
            if (!SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION))
                fail(L, "SSL_CTX_set_min_proto_version");
            if (!SSL_CTX_set_default_verify_paths(ctx))
                fail(L, "SSL_CTX_set_default_verify_paths");
        }

        void set_cert(lua_State* L, const char* cert, const char* key) {
            if (!SSL_CTX_use_certificate_chain_file(ctx, cert))
                fail(L, "SSL_CTX_use_certificate_chain_file");
            if (!SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM))
                fail(L, "SSL_CTX_use_PrivateKey_file");
            if (!SSL_CTX_check_private_key(ctx))
                fail(L, "SSL_CTX_check_private_key");
        }
    };

    struct session {
        SSL* ssl      = nullptr;
        bool finished = false;
        bool eof      = false;

        ~session() {
            close();
        }

        bool closed() const {
            return ssl == nullptr;
        }

        void close() {
            SSL_free(ssl);
            ssl = nullptr;
        }

        void init(lua_State* L, context& ctx, bool server, const char* host) {
            ssl = SSL_new(ctx.ctx);
            if (!ssl)
                fail(L, "SSL_new");
            BIO* input  = BIO_new(BIO_s_mem());
            BIO* output = BIO_new(BIO_s_mem());
            if (!input || !output) {
                BIO_free(input);
                BIO_free(output);
                fail(L, "BIO_new");
            }
            SSL_set_bio(ssl, input, output);
            if (server) {
                SSL_set_accept_state(ssl);
                return;
            }
            SSL_set_connect_state(ssl);
            SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr);
            if (host) {
                auto* param = SSL_get0_param(ssl);
                // IP literals use the IP subjectAltName and are not SNI names.
                if (!X509_VERIFY_PARAM_set1_ip_asc(param, host)) {
                    if (!X509_VERIFY_PARAM_set1_host(param, host, 0))
                        fail(L, "X509_VERIFY_PARAM_set1_host");
                    if (!SSL_set_tlsext_host_name(ssl, host))
                        fail(L, "SSL_set_tlsext_host_name");
                }
            }
        }

        void feed(lua_State* L, std::string_view data) {
            while (!data.empty()) {
                const auto n = BIO_write(SSL_get_rbio(ssl), data.data(), data.size() > INT_MAX ? INT_MAX : static_cast<int>(data.size()));
                if (n <= 0)
                    fail(L, "BIO_write");
                data.remove_prefix(n);
            }
        }

        int flush(lua_State* L) {
            auto* bio = SSL_get_wbio(ssl);
            char* bytes;
            const auto n = BIO_get_mem_data(bio, &bytes);
            if (n <= 0)
                return 0;
            lua_pushlstring(L, bytes, n);
            BIO_reset(bio);
            return 1;
        }

        int handshake(lua_State* L, std::string_view data) {
            feed(L, data);
            ERR_clear_error();
            const int ret = SSL_do_handshake(ssl);
            finished      = ret == 1;
            if (!finished && SSL_get_error(ssl, ret) != SSL_ERROR_WANT_READ)
                return fail(L, "SSL_do_handshake");
            return flush(L);
        }

        int read(lua_State* L, std::string_view data) {
            feed(L, data);
            luaL_Buffer b;
            luaL_buffinit(L, &b);
            for (;;) {
                char* p = luaL_prepbuffer(&b);
                ERR_clear_error();
                const auto n = SSL_read(ssl, p, LUAL_BUFFERSIZE);
                if (n <= 0) {
                    const int err = SSL_get_error(ssl, n);
                    if (err == SSL_ERROR_ZERO_RETURN) {
                        eof = true;
                        break;
                    }
                    if (err == SSL_ERROR_WANT_READ) {
#if defined(SSL_KEY_UPDATE_NONE) && !defined(LIBRESSL_VERSION_NUMBER)
                        // Send a requested TLS 1.3 KeyUpdate even on a receive-only stream.
                        if (SSL_get_key_update_type(ssl) == SSL_KEY_UPDATE_NOT_REQUESTED) {
                            if (SSL_key_update(ssl, SSL_KEY_UPDATE_NOT_REQUESTED) != 1 || SSL_do_handshake(ssl) != 1)
                                return fail(L, "TLS KeyUpdate");
                        }
#endif
                        break;
                    }
                    if (err == SSL_ERROR_WANT_WRITE && BIO_pending(SSL_get_wbio(ssl)))
                        break;
                    return fail(L, "SSL_read");
                }
                luaL_addsize(&b, n);
            }
            luaL_pushresult(&b);
            return 1;
        }

        int write(lua_State* L, std::string_view data) {
            while (!data.empty()) {
                ERR_clear_error();
                const int n = SSL_write(ssl, data.data(), data.size() > INT_MAX ? INT_MAX : static_cast<int>(data.size()));
                if (n <= 0)
                    return fail(L, "SSL_write");
                data.remove_prefix(n);
            }
            return flush(L);
        }
    };
}
