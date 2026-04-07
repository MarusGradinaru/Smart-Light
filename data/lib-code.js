
//------- Binary Buffer Reader class --------------------------------------

export class BinaryReader {
  constructor(arrayBuffer, startIndex = 0, littleEndian = true) {
    if (!(arrayBuffer instanceof ArrayBuffer))
      throw new Error("BinaryReader needs an ArrayBuffer");
    this.view = new DataView(arrayBuffer);
    this.idx = startIndex;
    this.littleEndian = littleEndian;
    this.decoder = new TextDecoder("utf-8");
  }

  _checkAvailable(bytesNeeded) {
    if (this.idx + bytesNeeded > this.view.byteLength)
      throw new Error("Out of bounds read");
  }

  get position() { return this.idx; }
  get remaining() { return this.view.byteLength - this.idx; }

  set position(newPos) {
    if (newPos < 0 || newPos > this.view.byteLength)
      throw new Error("Invalid position");
    this.idx = newPos;
  }

  skip(bytes) {
    this._checkAvailable(bytes);
    this.idx += bytes;
  }

  readBool() {
    this._checkAvailable(1);
    const val = this.view.getUint8(this.idx);
    this.idx += 1; return val > 0;
  }

  readUint8() {
    this._checkAvailable(1);
    const val = this.view.getUint8(this.idx);
    this.idx += 1; return val;
  }

  readInt8() {
    this._checkAvailable(1);
    const val = this.view.getInt8(this.idx);
    this.idx += 1; return val;
  }

  readUint16() {
    this._checkAvailable(2);
    const val = this.view.getUint16(this.idx, this.littleEndian);
    this.idx += 2; return val;
  }

  readInt16() {
    this._checkAvailable(2);
    const val = this.view.getInt16(this.idx, this.littleEndian);
    this.idx += 2; return val;
  }

  readUint32() {
    this._checkAvailable(4);
    const val = this.view.getUint32(this.idx, this.littleEndian);
    this.idx += 4; return val;
  }

  readInt32() {
    this._checkAvailable(4);
    const val = this.view.getInt32(this.idx, this.littleEndian);
    this.idx += 4; return val;
  }

  readFloat32() {
    this._checkAvailable(4);
    const val = this.view.getFloat32(this.idx, this.littleEndian);
    this.idx += 4; return val;
  }

  readStr8() {  // format: [len:1 byte][utf8 bytes]
    const len = this.readUint8();
    this._checkAvailable(len);
    const bytes = new Uint8Array(this.view.buffer, this.view.byteOffset + this.idx, len);
    this.idx += len; return this.decoder.decode(bytes);
  }
}


// ----- Binary Buffer Writer class ------------------------------------------

export class BinaryWriter {
  constructor(capacity) {
    this._capacity = capacity;
    this._buffer   = new ArrayBuffer(capacity);
    this._view     = new DataView(this._buffer);
    this._index    = 0;
    this._error    = false;
  }

  hasError()     { return this._error; }
  size()         { return this._index; }
  capacity()     { return this._capacity; }
  remaining()    { return this._capacity - this._index; }
  reset()        { this._index = 0; this._error = false; }
  setError()     { this._error = true; return false; }
  toUint8Array() { return new Uint8Array(this._buffer, 0, this._index); }

  skip(bytes) {
    if (!this._ensureCapacity(bytes)) return false;
    this._index += bytes; return true;
  }

  // ---------- Write methods ----------

  writeUint8(value) {
    if (!this._ensureCapacity(1)) return false;
    this._view.setUint8(this._index++, value);
    return true;
  }

  writeBool(value) {
    return this.writeUint8(value ? 1 : 0);
  }

  writeUint16(value) {
    if (!this._ensureCapacity(2)) return false;
    this._view.setUint16(this._index, value, true);
    this._index += 2;
    return true;
  }

  writeUint32(value) {
    if (!this._ensureCapacity(4)) return false;
    this._view.setUint32(this._index, value, true);
    this._index += 4;
    return true;
  }

  writeInt8(value) {
    if (!this._ensureCapacity(1)) return false;
    this._view.setInt8(this._index++, value);
    return true;
  }

  writeInt16(value) {
    if (!this._ensureCapacity(2)) return false;
    this._view.setInt16(this._index, value, true);
    this._index += 2;
    return true;
  }

  writeInt32(value) {
    if (!this._ensureCapacity(4)) return false;
    this._view.setInt32(this._index, value, true);
    this._index += 4;
    return true;
  }

  writeFloat32(value) {
    if (!this._ensureCapacity(4)) return false;
    this._view.setFloat32(this._index, value, true);
    this._index += 4;
    return true;
  }

  writeBytes(data) {  // data = Uint8Array [indexed] or ArrayBuffer [raw memory]
    const src = data instanceof Uint8Array ? data : new Uint8Array(data);
    if (!this._ensureCapacity(src.byteLength)) return false;
    if (src.byteLength > 0) {
      new Uint8Array(this._buffer, this._index, src.byteLength).set(src);
      this._index += src.byteLength; }
    return true;
  }

  writeStr8(str) {
    if (!str && str !== '') return false;
    const encoded = new TextEncoder().encode(str);
    if (encoded.byteLength > 255) return this.setError();
    return this.writeUint8(encoded.byteLength) && this.writeBytes(encoded);
  }
  writeEmptyStr8() { return this.writeUint8(0); }

  // ---------- Private ----------

  _ensureCapacity(needed) {
    if (this._error) return false;
    if (this._index + needed > this._capacity) { this._error = true; return false; }
    return true;
  }
}


//------- Slider class -----------------------------------------------

export class MobileSlider {
  constructor(sliderId, labelId, {min = 0, max = 100, initVal = 0, step = 1,
      usePercent = true, unit = null, onChange = null} = {}) {
    this.track = document.getElementById(sliderId);
    this.label = document.getElementById(labelId);
    this.thumb = this.track.querySelector('.slider-thumb');
    this.fill = this.track.querySelector('.slider-fill');

    if (step < 1) step = 1;
    this.min = min; this.max = max; this.value = initVal;
    this.step = step; this.usePerc = usePercent, this.unit = unit;
    this.onChangeCb = onChange;

    this.isDragging = false;
    this.percentage = 0;

    this.thumb.addEventListener('mousedown', this.startDrag.bind(this));
    this.thumb.addEventListener('touchstart', this.startDrag.bind(this), { passive: false });
    this.track.addEventListener('click', this.handleTrackClick.bind(this));
    this.track.addEventListener('keydown', this.handleKeyDown.bind(this));
    document.addEventListener('mousemove', this.drag.bind(this));
    document.addEventListener('touchmove', this.drag.bind(this), { passive: false });
    document.addEventListener('mouseup', this.stopDrag.bind(this));
    document.addEventListener('touchend', this.stopDrag.bind(this));

    this.updatePosition(this.value);
  }

  //-------------------------------------------------------------------- public

  getValue() { return this.value; }
  getPercent() { return this.percentage; }
  isMin() { return this.value === this.min; }
  isMax() { return this.value === this.max; }

  usePercent(value, updGUI = false) { this.usePerc = value; this.updatePosition(this.value, updGUI); }
  setValue(value, updGUI = false) { this.updatePosition(value, updGUI); }
  setToMin(updGUI = false) { this.updatePosition(this.min, updGUI); }
  setToMax(updGUI = false) { this.updatePosition(this.max, updGUI); }
  applyChanges() { this.onChangeCb?.(this.value, false); }

  setUserDelta(delta) { this.updatePosition(this.value+delta, false, true); }

  setStep(step, updGUI = false) { 
    if (step < 1) step = 1; this.step = step; 
    this.updatePosition(this.value, updGUI);
  }

  newSetup(min, max, initVal, usePercent, step = 1, unit = null, updGUI = false) {
    if (step < 1) step = 1; 
    this.min = min; this.max = max; this.value = initVal;
    this.step = step; this.usePerc = usePercent; this.unit = unit;
    this.updatePosition(this.value, updGUI);
  }

  //-------------------------------------------------------------------- private

  handleKeyDown(e) {
    const multiplier = e.shiftKey ? 10 : 1;
    const keys = {
      ArrowRight: this.step * multiplier,
      ArrowUp:    this.step * multiplier,
      ArrowLeft:  -this.step * multiplier,
      ArrowDown:  -this.step * multiplier,
    };
    if (!(e.key in keys)) return;
    e.preventDefault();
    this.updatePosition(this.value + keys[e.key], false, true);
  }

  startDrag(e) {
    e.preventDefault();
    this.isDragging = true;
    this.thumb.style.transition = 'none';
    this.fill.style.transition = 'none';
  }

  drag(e) {
    if (!this.isDragging) return;
    e.preventDefault();
    const clientX = e.type.includes('touch') ? e.touches[0].clientX : e.clientX;
    this.updateFromPosition(clientX);
  }

  stopDrag() {
    if (!this.isDragging) return;
    this.isDragging = false;
    this.thumb.style.transition = '';
    this.fill.style.transition = '';
  }

  handleTrackClick(e) {
    if (e.target === this.thumb) return;
    const clientX = e.type.includes('touch') ? e.touches[0].clientX : e.clientX;
    this.updateFromPosition(clientX);
  }

  updateFromPosition(clientX) {
    const rect = this.track.getBoundingClientRect();
    const offsetX = clientX - rect.left;
    const percent = Math.max(0, Math.min(1, offsetX / rect.width));
    let newValue = this.min + percent * (this.max - this.min);
    newValue = Math.round(newValue / this.step) * this.step;
    this.updatePosition(newValue, false, true);
  }

  updatePosition(value, updGUI = false, userAction = false) {
    this.value = Math.max(this.min, Math.min(this.max, value));
    this.percentage = ((this.value - this.min) / (this.max - this.min)) * 100;
    this.thumb.style.left = this.percentage + '%';
    this.fill.style.width = this.percentage + '%';
    if (this.value === this.min) this.thumb.classList.add('at-min');
      else this.thumb.classList.remove('at-min');
    if (this.usePerc) this.label.innerText = this.percentage.toFixed(1) + " %";
      else if (!this.unit) this.label.innerText = this.value;
        else this.label.innerHTML = this.value + ' ' + unit;
    if (userAction) this.onChangeCb?.(this.value, false);
      else if (updGUI) this.onChangeCb?.(this.value, true);
  }
}


//------- WebSocket Client class --------------------------------------

export class WebSocketCli {
  constructor(name, url, cmdHB = 0, {protocol = null, hbInterval = 4000,
    hbTimeout = 2000, rcMinInt = 2000, rcMaxInt = 35000, rcGrowth = 1.5,
    onOpen    = null,   // callback: ()           => {}
    onClose   = null,   // callback: ()           => {}
    onBinary  = null,   // callback: (code, buff) => {}
    onText    = null,   // callback: (text)       => {}
    onError   = null    // callback: (error)      => {}
  } = {}) {
    this.name = name; this.url = url; this.protocol = protocol; this.cmdHB = cmdHB;
    this.hbInterval = hbInterval; this.hbTimeout = hbTimeout; this.rcMinInt = rcMinInt;
    this.rcMaxInt = rcMaxInt; this.rcGrowth = rcGrowth;
    this.onOpenCb = onOpen; this.onCloseCb = onClose;
    this.onBinaryCb = onBinary; this.onTextCb = onText; this.onErrorCb = onError;
    this._ws = null; this._rcTimer = null; this._rcInterval = rcMinInt;
    this._hbTimer = null; this._hbWatchdog = null;
  }

  // ------------------------------------------------------------------ public

  open() { this._rcInterval = this.rcMinInt; this._connect(); }

  close() {
    this._stopHeartbeat();
    if (this._rcTimer) { clearTimeout(this._rcTimer); this._rcTimer = null; }
    if (this._ws) {
      this._ws.onclose = null; this._ws.onopen = null;
      this._ws.onmessage = null; this._ws.onerror = null;
      this._ws.close();
      this._ws = null;
      console.log(`${this.name} Socket was closed by the user`);
      this.onCloseCb?.();
    }
  }

  send(buffer) {
    if (this._ws?.readyState === WebSocket.OPEN)
      { this._ws.send(buffer); return true; }
    console.log(`${this.name} Socket is closed – cannot send`);
    return false;
  }

  sendCmd(cmd) {
    const buf = new Uint8Array(2);
    buf[0] = cmd & 0xFF;
    buf[1] = (cmd >> 8) & 0xFF;
    return this.send(buf);
  }

  get readyState() { return this._ws?.readyState ?? WebSocket.CLOSED; }

  // ----------------------------------------------------------------- private

  _connect() {
    this._ws = this.protocol ? new WebSocket(this.url, this.protocol) : new WebSocket(this.url);
    this._ws.binaryType = "arraybuffer";

    this._ws.onopen = () => {
      console.log(`${this.name} Socket: Open`);
      this._rcInterval = this.rcMinInt;
      if (this._rcTimer) { clearTimeout(this._rcTimer); this._rcTimer = null; }
      this._startHeartbeat();
      this.onOpenCb?.();
    };

    this._ws.onclose = () => {
      this._stopHeartbeat(); console.log(`${this.name} Socket: Closed`); this.onCloseCb?.();
      this._handleReconnect();
    };

    this._ws.onerror = (error) => {
      console.log(`${this.name} Socket: Error`);
      this.onErrorCb?.(error);
    };

    this._ws.onmessage = (event) => {
      if (typeof event.data === 'string') { this.onTextCb?.(event.data); return; }
      const buff = new Uint8Array(event.data);
      const cmdCode = buff.length >= 2 ? buff[0] | (buff[1] << 8) : 0;
      if (cmdCode === this.cmdHB) { clearTimeout(this._hbWatchdog); this._hbWatchdog = null; return; }
      this.onBinaryCb?.(cmdCode, event.data);
    };
  }

  _handleReconnect() {
    console.log(`${this.name} Socket: Reconnecting in ${this._rcInterval / 1000}s...`);
    this._rcTimer = setTimeout(() => this._connect(), this._rcInterval);
    this._rcInterval = Math.min(this._rcInterval * this.rcGrowth, this.rcMaxInt);
  }

  _startHeartbeat() {
    if (this.cmdHB === 0) return;
    this._stopHeartbeat();
    this._hbTimer = setInterval(() => {
      if (this._ws?.readyState !== WebSocket.OPEN) return;
      this.sendCmd(this.cmdHB);
      if (this._hbWatchdog === null)
        this._hbWatchdog = setTimeout(() => {
          this._stopHeartbeat();
          console.log(`${this.name} Socket: Heartbeat timeout !`);
          this._ws.onclose = null; this._ws.onopen = null;
          this._ws.onmessage = null; this._ws.onerror = null;
          this._ws.close();
          this.onCloseCb?.();
          this._handleReconnect();
        }, this.hbTimeout);
    }, this.hbInterval);
  }

  _stopHeartbeat() {
    if (this.cmdHB === 0) return;
    if (this._hbTimer !== null) { clearInterval(this._hbTimer); this._hbTimer = null; }
    if (this._hbWatchdog !== null) { clearTimeout(this._hbWatchdog); this._hbWatchdog = null; }
  }
}
