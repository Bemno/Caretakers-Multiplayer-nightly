-- Writes a file whole or not at all: into <path>.tmp first, which takes the old
-- file's place only once every byte is written. A full disk used to leave an
-- empty file where the good one was; it may show in the write or only in the
-- close. Returns true, or false and why, with the old file as it was.
return function(path, text)
    local tmp = path .. ".tmp"
    -- Only the .tmp is there: the game died between the remove and the rename
    -- below, and it is the last good file.
    local f = io.open(path, "rb")
    if f then f:close() else os.rename(tmp, path) end
    local err
    f, err = io.open(tmp, "wb")
    if not f then return false, err end
    local okW, errW = f:write(text)
    local okC, errC = f:close()
    if not (okW and okC) then
        os.remove(tmp)
        return false, errW or errC
    end
    os.remove(path)
    local okR, errR = os.rename(tmp, path)
    return okR and true or false, errR
end
