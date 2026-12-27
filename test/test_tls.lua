local lt <const> = require "ltest"
local tls <const> = require "bee.tls"
local tests <const> = lt.test "tls"

function tests:test_client()
    local ctx = tls.newctx()
    local client <close> = tls.newtls("client", ctx, "localhost")
    ctx = nil
    collectgarbage()
    assert(not client:finished())
    local hello <const> = client:handshake()
    assert(#hello > 5 and hello:byte(1) == 22)
    assert(not client:finished())
    assert(not pcall(client.read, client, ""))
    assert(not pcall(client.write, client, "data"))
    client:close()
    client:close()
    assert(not pcall(client.handshake, client))
    assert(not pcall(client.finished, client))
end

function tests:test_arguments()
    local ctx <const> = tls.newctx()
    assert(not pcall(ctx.set_cert, ctx, "missing-cert.pem", "missing-key.pem"))
    assert(not pcall(tls.newtls, "invalid", ctx))
    assert(not pcall(tls.newtls, "client", io.stdout))
    assert(not pcall(tls.newtls, "client", ctx, "host\0name"))
    local client <close> = tls.newtls("client", ctx)
    assert(not pcall(client.close, ctx))
    assert(not pcall(ctx.set_cert, client, "a", "b"))
end
