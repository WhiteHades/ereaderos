-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Optional local controller channel. No timer, widget or hardware actuator.
local M = {}

function M.install(ui, device, options)
    options = options or {}
    local inherited = os.getenv("EREADEROS_POWER_FD")
    if inherited == nil then return {close = function() end} end
    assert(inherited:match("^%d+$") and #inherited <= 4,
        "invalid inherited power descriptor")
    local fd = tonumber(inherited)
    assert(fd >= 3 and fd < 1024, "power descriptor outside native input range")
    local ffi = require("ffi")
    require("ffi/posix_h")
    ffi.cdef[[
        struct ereaderos_app_power_request {
            int32_t seconds, microseconds;
            uint16_t type, operation;
            int32_t id;
        };
        int ereaderos_app_power_configure(int);
        int ereaderos_app_power_receive_request(int,
            struct ereaderos_app_power_request *, unsigned);
        int ereaderos_app_power_send_reply(int,
            const struct ereaderos_app_power_request *, uint16_t);
    ]]
    local native = ffi.load(options.library or
        "/usr/lib/ereaderos/libereaderos-frontlight.so")
    local input = device.input
    local path = "ereaderos:power-controller"
    local count = 0
    for _ in pairs(input.opened_devices) do count = count + 1 end
    assert(not input.opened_devices[path] and count < 8,
        "power input slot unavailable")
    assert(native.ereaderos_app_power_configure(fd) == 0,
        "power channel must be a connected nonblocking local sequence socket")
    -- Input owns the descriptor after fdopen, including its error cleanup.
    assert(input:fdopen(fd, path, "ereaderOS power") == fd,
        "cannot register power input")
    local active, last_id = true, 0
    local previous = assert(ui.event_handlers.__default__)
    local wrapper
    local controller = {}
    function controller.close()
        if not active then return end
        active = false
        input:close(path)
        if ui.event_handlers.__default__ == wrapper then
            ui.event_handlers.__default__ = previous
        end
    end
    local function retire(err)
        controller.close()
        require("logger").warn("ereaderOS power channel retired:", tostring(err))
    end
    local stamp = ffi.new("struct timespec[1]")
    local function now_ms()
        assert(ffi.C.clock_gettime(ffi.C.CLOCK_MONOTONIC, stamp) == 0,
            "power lease clock unavailable")
        local sec, ns = tonumber(stamp[0].tv_sec), tonumber(stamp[0].tv_nsec)
        assert(sec >= 0 and ns >= 0 and ns < 1000000000,
            "invalid power lease clock")
        return sec * 1000 + math.floor(ns / 1000000)
    end
    local function valid(request)
        return request.seconds == 0 and request.microseconds == 0
            and request.type == 32766 and request.operation >= 1
            and request.operation <= 3 and request.id > last_id
            and request.id <= 2147483647
    end
    local function reply(request, success)
        assert(native.ereaderos_app_power_send_reply(fd, request,
            success and 0 or 1) == 0, "power reply failed")
    end
    local function dispatch(first)
        assert(valid(first), "invalid or stale power request")
        last_id = tonumber(first.id)
        if first.operation == 3 then reply(first, true); return end
        if first.operation ~= 1 then reply(first, false); return end
        local deadline = now_ms() + 30000
        local saved, err = dofile(options.save_module or
            "/usr/share/ereaderos/ereaderos-power-save.lua").capture(ui)
        assert(now_ms() < deadline, "power save exceeded app lease")
        reply(first, saved)
        if not saved then
            require("logger").warn("ereaderOS power save failed:", err)
            return
        end
        -- Stay inside the input handler. No UI timers, input or repaints run
        -- until RESTORE. The controller sends only one outstanding request.
        local request = ffi.new("struct ereaderos_app_power_request[1]")
        local drained = false
        while active do
            local remaining = deadline - now_ms()
            assert(remaining > 0, "power app lease expired")
            local rc = native.ereaderos_app_power_receive_request(fd, request,
                math.min(30000, remaining))
            assert(rc == 0, "power request receive failed: " .. tonumber(rc))
            assert(now_ms() < deadline and valid(request[0]),
                "invalid, stale or expired power request")
            last_id = tonumber(request[0].id)
            local op = tonumber(request[0].operation)
            if op == 3 then reply(request[0], true); return end
            if op == 2 and not drained then
                local ok, completed, drain_error = pcall(ui.waitForVSync, ui)
                local success = ok and completed == true
                reply(request[0], success)
                if success then drained = true end
                if not success then
                    require("logger").warn("ereaderOS display drain failed:",
                        ok and drain_error or completed)
                end
            else
                reply(request[0], false)
            end
        end
    end
    local function protected_dispatch(request)
        local ok, err = xpcall(function() dispatch(request) end, debug.traceback)
        if not ok then retire(err) end
    end
    wrapper = function(event)
        if not active then return previous(event) end
        local raw = event.handler == "onGenericInput" and event.args[1]
        if raw and tonumber(raw.fd) == fd then
            local request = ffi.new("struct ereaderos_app_power_request")
            request.seconds, request.microseconds = raw.time.sec, raw.time.usec
            request.type, request.operation, request.id = raw.type, raw.code, raw.value
            protected_dispatch(request)
            return
        end
        if event.handler == "onInputError" and event.args[1] == 32 then
            -- InputError has no source FD. Check this socket before deciding
            -- whether its EOF caused the error; preserve other input errors.
            local request = ffi.new("struct ereaderos_app_power_request[1]")
            local rc = native.ereaderos_app_power_receive_request(fd, request, 0)
            if rc == 0 then protected_dispatch(request[0]); return end
            if rc ~= 4 then retire("power channel input error " .. tonumber(rc)) end
        end
        return previous(event)
    end
    ui.event_handlers.__default__ = wrapper
    return controller
end

return M
