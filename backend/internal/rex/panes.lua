-- Every terminal on this machine's Rex server, with its processes and the
-- status its programs reported, as JSON on stdout: what rex.go's Panes reads.
-- Run with `rex do -`. Read only: it attaches to each session to see its
-- windows (session.view needs that; the attachment ends with this script's
-- connection), and calls the terminal's own `process` and `program_status`.
local host = rex.call("server.status", {}).host_id
local out = {}
for _, s in ipairs(rex.call("session.list", {}).sessions or {}) do
  local ok, attached = pcall(rex.call, "session.attach", {session_id = s.session_id})
  if ok and attached then
    for _, w in ipairs(attached.view.windows or {}) do
      for _, layer in ipairs(w.layers or {}) do
        for _, b in ipairs(layer.blocks or {}) do
          if b.host_id == host and b.creator_name == "com.superlogical.terminal" then
            local args = {session_id = s.session_id, block_id = b.block_id}
            args.method = "process"
            local okp, p = pcall(rex.call, "block.method", args)
            args.method = "program_status"
            local oks, st = pcall(rex.call, "block.method", args)
            if okp then
              out[#out + 1] = {session = s.session_id, block = b.block_id, process = p,
                status = oks and st or {}}
            end
          end
        end
      end
    end
  end
end
print(rex.json.encode({panes = out}))
