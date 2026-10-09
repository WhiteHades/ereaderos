-- Lightweight border feedback for a VirtualKeyboard instance.
-- Copyright (C) 2026 ereaderOS contributors
-- SPDX-License-Identifier: AGPL-3.0-or-later

local M = {}

local ROW_LIMIT = 8
local COLUMN_LIMIT = 32
local KEY_LIMIT = 128
local FEEDBACK_SECONDS = 0.25

local unpack_values = unpack or table.unpack

local function pack(...)
    return { n = select("#", ...), ... }
end

local function is_dense_array(value, limit)
    if type(value) ~= "table" then return false, 0 end
    local count = 0
    local highest = 0
    for index in pairs(value) do
        if type(index) ~= "number" or index < 1 or index % 1 ~= 0 then
            return false, 0
        end
        count = count + 1
        if index > highest then highest = index end
        if count > limit then return false, 0 end
    end
    if count ~= highest then return false, 0 end
    return true, count
end

local function validate_layout(layout)
    local valid, row_count = is_dense_array(layout, ROW_LIMIT)
    if not valid or row_count == 0 then
        return nil, "unsupported keyboard layout rows"
    end

    local keys, total = {}, 0
    for row_index = 1, row_count do
        local row_valid, column_count = is_dense_array(layout[row_index], COLUMN_LIMIT)
        if not row_valid or column_count == 0 then
            return nil, "unsupported keyboard layout columns"
        end
        for column_index = 1, column_count do
            local key = layout[row_index][column_index]
            if type(key) ~= "table" or type(key.onTapSelect) ~= "function"
                or type(key[1]) ~= "table" or type(key[1].dimen) ~= "table" then
                return nil, "unsupported keyboard key"
            end
            if keys[key] then return nil, "duplicate keyboard key" end
            keys[key] = true
            total = total + 1
            if total > KEY_LIMIT then return nil, "unsupported keyboard key count" end
        end
    end
    return keys
end

function M.install(keyboard, UIManager)
    if type(keyboard) ~= "table" or type(UIManager) ~= "table"
        or type(UIManager.scheduleIn) ~= "function"
        or type(UIManager.unschedule) ~= "function"
        or type(UIManager.setDirty) ~= "function" then
        return nil, "unsupported keyboard feedback host"
    end

    local existing = rawget(keyboard, "_ereaderos_key_feedback")
    if existing and not existing.destroyed then
        return existing
    end

    local initial_keys, layout_error = validate_layout(keyboard.layout)
    if not initial_keys then return nil, layout_error end
    if type(keyboard.initLayer) ~= "function" or type(keyboard.onCloseWidget) ~= "function" then
        return nil, "unsupported keyboard lifecycle"
    end

    local state = {
        keyboard = keyboard,
        UIManager = UIManager,
        hooks = {},
        active_key = nil,
        timer = nil,
        generation = 0,
        destroyed = false,
    }

    local function cancel_timer()
        state.generation = state.generation + 1
        if state.timer then
            UIManager:unschedule(state.timer)
            state.timer = nil
        end
    end

    local function restore_active(mark_dirty)
        local key = state.active_key
        if not key then return end
        state.active_key = nil
        local hook = state.hooks[key]
        if hook then
            key[1].inner_bordersize = hook.active_border
            if mark_dirty then
                UIManager:setDirty(keyboard, "ui", key[1].dimen)
            end
        end
    end

    local function clear_feedback(mark_dirty)
        cancel_timer()
        restore_active(mark_dirty)
    end

    local function unhook_all()
        for key, hook in pairs(state.hooks) do
            key.onTapSelect = hook.original_tap
            if state.active_key == key then
                key[1].inner_bordersize = hook.active_border
            end
        end
        state.hooks = {}
        state.active_key = nil
    end

    local function is_current(key, layout)
        return not state.destroyed and keyboard.visible
            and keyboard.layout == layout and state.hooks[key] ~= nil
    end

    local function attach(keys, layout)
        for key in pairs(keys) do
            local hook = {
                original_tap = key.onTapSelect,
                active_border = nil,
            }
            state.hooks[key] = hook
            key.onTapSelect = function(key_self, ...)
                local result = pack(hook.original_tap(key_self, ...))
                if key_self == key and is_current(key, layout) then
                    cancel_timer()
                    if state.active_key and state.active_key ~= key then
                        restore_active(true)
                    end
                    if state.active_key ~= key then
                        hook.active_border = key[1].inner_bordersize
                    end
                    state.active_key = key
                    key[1].inner_bordersize = key.focused_bordersize
                        or (hook.active_border or 0) + 1
                    UIManager:setDirty(keyboard, "ui", key[1].dimen)

                    local generation = state.generation
                    local timer
                    timer = function()
                        if state.timer ~= timer or state.generation ~= generation then return end
                        state.timer = nil
                        if state.active_key == key and is_current(key, layout) then
                            restore_active(true)
                        end
                    end
                    state.timer = timer
                    UIManager:scheduleIn(FEEDBACK_SECONDS, timer)
                end
                return unpack_values(result, 1, result.n)
            end
        end
    end

    local original_init_layer = keyboard.initLayer
    local original_close_widget = keyboard.onCloseWidget
    local function wrapped_init_layer(_, ...)
        clear_feedback(false)
        unhook_all()
        local result = pack(original_init_layer(keyboard, ...))
        local keys = validate_layout(keyboard.layout)
        if keys then attach(keys, keyboard.layout) end
        return unpack_values(result, 1, result.n)
    end
    local function wrapped_close_widget(_, ...)
        clear_feedback(false)
        local result = pack(original_close_widget(keyboard, ...))
        return unpack_values(result, 1, result.n)
    end

    state.destroy = function()
        if state.destroyed then return end
        clear_feedback(true)
        unhook_all()
        if keyboard.initLayer == wrapped_init_layer then keyboard.initLayer = original_init_layer end
        if keyboard.onCloseWidget == wrapped_close_widget then keyboard.onCloseWidget = original_close_widget end
        if rawget(keyboard, "_ereaderos_key_feedback") == state then
            keyboard._ereaderos_key_feedback = nil
        end
        state.destroyed = true
    end

    keyboard._ereaderos_key_feedback = state
    keyboard.initLayer = wrapped_init_layer
    keyboard.onCloseWidget = wrapped_close_widget
    attach(initial_keys, keyboard.layout)
    return state
end

return M
