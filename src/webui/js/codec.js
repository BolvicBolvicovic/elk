/* Modbus tables and point values: pure functions, no DOM. */
const codec = (function () {
  const SPACES = ["coil", "discrete", "input", "holding"];

  function isBit(space) { return space === "coil" || space === "discrete"; }
  /* The registers of one point to text: undo the byte order of each register, then the word order. */
  function decode(pt, regs) {
    var w = regs.slice(), dv;
    if (pt.type === "bit") { return regs[0] ? "1" : "0"; }
    if (pt.byte_order === "little") { w = w.map(function (r) { return ((r & 255) << 8) | (r >> 8); }); }
    if (pt.type === "string") {
      var s = "";
      w.forEach(function (r) { s += String.fromCharCode(r >> 8, r & 255); });
      return s.replace(/[\0 ]+$/, "").replace(/[^\x20-\x7e]/g, "?");
    }
    if (pt.word_order === "low-first") { w.reverse(); }
    dv = new DataView(new ArrayBuffer(8));
    w.forEach(function (r, k) { dv.setUint16(k * 2, r); });
    switch (pt.type) {
      case "u16": return String(dv.getUint16(0));
      case "s16": return String(dv.getInt16(0));
      case "u32": return String(dv.getUint32(0));
      case "s32": return String(dv.getInt32(0));
      case "float32": return String(parseFloat(dv.getFloat32(0).toPrecision(8)));
      case "u64": return dv.getBigUint64(0).toString();
      case "s64": return dv.getBigInt64(0).toString();
      case "float64": return String(dv.getFloat64(0));
    }
    return "?";
  }

  return { SPACES, isBit, decode };
}());
