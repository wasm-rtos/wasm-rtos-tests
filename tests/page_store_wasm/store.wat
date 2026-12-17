;; A page store's slots as a .wasm module (kind os_page_io): 256 slots of 4 KiB in its own memory, after them
;; the area its cabi_realloc hands out for the frames it is given (wasm-rtos-vm decision 69).
(module
  (memory (export "memory") 17)
  (global $top (mut i32) (i32.const 1048576))
  (global $writes (mut i32) (i32.const 0))
  (global $reads (mut i32) (i32.const 0))
  (func (export "cabi_realloc") (param $old i32) (param $old_size i32) (param $align i32) (param $size i32)
        (result i32) (local $at i32)
    (local.set $at (global.get $top))
    (global.set $top (i32.add (global.get $top) (local.get $size)))
    (local.get $at))
  ;; write(slot, frame): -WM_EIO (-28) for a slot past the last.
  (func (export "write") (param $slot i32) (param $at i32) (param $size i32) (result i32)
    (if (i32.ge_u (local.get $slot) (i32.const 256)) (then (return (i32.const -28))))
    (memory.copy (i32.mul (local.get $slot) (i32.const 4096)) (local.get $at) (local.get $size))
    (global.set $writes (i32.add (global.get $writes) (i32.const 1)))
    (i32.const 0))
  (func (export "read") (param $slot i32) (param $at i32) (param $size i32) (result i32)
    (if (i32.ge_u (local.get $slot) (i32.const 256)) (then (return (i32.const -28))))
    (memory.copy (local.get $at) (i32.mul (local.get $slot) (i32.const 4096)) (local.get $size))
    (global.set $reads (i32.add (global.get $reads) (i32.const 1)))
    (i32.const 0))
  ;; For the test: how many frames it took and gave back.
  (func (export "writes") (result i32) (global.get $writes))
  (func (export "reads") (result i32) (global.get $reads)))
