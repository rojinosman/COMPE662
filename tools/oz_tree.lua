-- OZ tree version-5 payload dissector, for IEEE802_15_4SendReceive.
-- 12-byte common header plus type-only fields. Install in Wireshark's
-- personal Lua plugins directory and restart/reload. Uses PAN 0x1234.
-- This does not capture packets.
local oz = Proto("oztree", "OZ Data Collection Tree")
local names = {
    [1]="PROBE", [2]="HEARTBEAT", [3]="JOIN_REQ", [4]="JOIN_RESP",
    [5]="JOIN_ACK", [6]="DATA", [7]="NETID_REQ", [8]="NETID_RESP"
}
local statuses = {
    [0]="OK", [1]="Address exhausted", [2]="Invalid parent"
}
-- On-air size of each type, including the 12-byte header.
local sizes = {
    [1]=25, [2]=31, [3]=28, [4]=30, [5]=29, [6]=31, [7]=28, [8]=31
}
local f = {
    signature=ProtoField.string("oztree.signature", "Signature"),
    version=ProtoField.uint8("oztree.version", "Version", base.DEC),
    kind=ProtoField.uint8("oztree.type", "Message type", base.DEC, names),
    source=ProtoField.uint16("oztree.source", "Original source", base.HEX),
    destination=ProtoField.uint16("oztree.destination", "Final destination", base.HEX),
    sequence=ProtoField.uint16("oztree.sequence", "Message/data sequence", base.DEC),
    transaction=ProtoField.uint16("oztree.transaction", "Join transaction", base.DEC),
    parent=ProtoField.uint16("oztree.parent", "Parent", base.HEX),
    assigned=ProtoField.uint16("oztree.assigned", "Assigned address", base.HEX),
    hop=ProtoField.uint8("oztree.hop", "Origin hop count", base.DEC),
    ttl=ProtoField.uint8("oztree.ttl", "Remaining hops", base.DEC),
    value=ProtoField.uint16("oztree.value", "Sensor value / network ID", base.DEC),
    uid=ProtoField.uint64("oztree.uid", "Device UID", base.HEX),
    session=ProtoField.uint32("oztree.session", "Device boot session", base.HEX),
    tx_dbm=ProtoField.int8("oztree.tx_dbm", "Sent at transmit power (dBm)", base.DEC),
    status=ProtoField.uint8("oztree.status", "Status", base.DEC, statuses),
    flags=ProtoField.uint8("oztree.flags", "Flags: RSSI=1 ADV=2", base.HEX),
    rssi=ProtoField.int16("oztree.link_rssi", "Probe RSSI measured by the parent (dBm)", base.DEC),
}
oz.fields = f

local function address(value)
    return string.format("%u:%u", math.floor(value / 256), value % 256)
end

function oz.dissector(buffer, pinfo, tree)
    if buffer:len() < 12 or buffer(0,2):string() ~= "OZ" or
       buffer(2,1):uint() ~= 5 then
        return 0
    end
    local kind = buffer(3,1):uint()
    local expected = sizes[kind]
    if expected == nil or buffer:len() ~= expected then
        return 0
    end
    pinfo.cols.protocol = "OZ Tree"
    pinfo.cols.info = string.format("%s %s -> %s seq=%u txn=%u",
        names[kind] or "UNKNOWN", address(buffer(4,2):le_uint()),
        address(buffer(6,2):le_uint()), buffer(8,2):le_uint(),
        buffer(10,2):le_uint())
    local subtree = tree:add(oz, buffer(0, expected))
    subtree:add(f.signature, buffer(0,2))
    subtree:add(f.version, buffer(2,1))
    subtree:add(f.kind, buffer(3,1))
    subtree:add_le(f.source, buffer(4,2))
    subtree:add_le(f.destination, buffer(6,2))
    subtree:add_le(f.sequence, buffer(8,2))
    subtree:add_le(f.transaction, buffer(10,2))
    if kind == 1 then
        subtree:add_le(f.uid, buffer(12,8))
        subtree:add_le(f.session, buffer(20,4))
        subtree:add(f.tx_dbm, buffer(24,1))
    elseif kind == 2 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add(f.hop, buffer(14,1))
        subtree:add(f.flags, buffer(15,1))
        subtree:add_le(f.uid, buffer(16,8))
        subtree:add_le(f.session, buffer(24,4))
        subtree:add_le(f.rssi, buffer(28,2))
        subtree:add(f.tx_dbm, buffer(30,1))
    elseif kind == 3 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add(f.hop, buffer(14,1))
        subtree:add_le(f.uid, buffer(15,8))
        subtree:add_le(f.session, buffer(23,4))
        subtree:add(f.tx_dbm, buffer(27,1))
    elseif kind == 4 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add_le(f.assigned, buffer(14,2))
        subtree:add(f.hop, buffer(16,1))
        subtree:add(f.status, buffer(17,1))
        subtree:add_le(f.uid, buffer(18,8))
        subtree:add_le(f.session, buffer(26,4))
    elseif kind == 5 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add(f.hop, buffer(14,1))
        subtree:add(f.ttl, buffer(15,1))
        subtree:add_le(f.uid, buffer(16,8))
        subtree:add_le(f.session, buffer(24,4))
        subtree:add(f.tx_dbm, buffer(28,1))
    elseif kind == 6 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add(f.hop, buffer(14,1))
        subtree:add(f.ttl, buffer(15,1))
        subtree:add_le(f.value, buffer(16,2))
        subtree:add_le(f.uid, buffer(18,8))
        subtree:add_le(f.session, buffer(26,4))
        subtree:add(f.tx_dbm, buffer(30,1))
    elseif kind == 7 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add(f.hop, buffer(14,1))
        subtree:add(f.ttl, buffer(15,1))
        subtree:add_le(f.uid, buffer(16,8))
        subtree:add_le(f.session, buffer(24,4))
    elseif kind == 8 then
        subtree:add_le(f.parent, buffer(12,2))
        subtree:add_le(f.assigned, buffer(14,2))
        subtree:add(f.hop, buffer(16,1))
        subtree:add(f.ttl, buffer(17,1))
        subtree:add(f.status, buffer(18,1))
        subtree:add_le(f.uid, buffer(19,8))
        subtree:add_le(f.session, buffer(27,4))
    end
    return expected
end

DissectorTable.get("wpan.panid"):add(0x1234, oz)
