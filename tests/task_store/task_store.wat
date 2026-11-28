;; For main.c: grows its memory one page at a time, up to 63 more, until memory.grow refuses; returns how many it got.
(module
  (memory 1 64)
  (func (export "app_main") (result i32)
    (local $n i32)
    (block $done
      (loop $more
        (br_if $done (i32.eq (memory.grow (i32.const 1)) (i32.const -1)))
        (local.set $n (i32.add (local.get $n) (i32.const 1)))
        (br_if $done (i32.ge_u (local.get $n) (i32.const 63)))
        (br $more)))
    (local.get $n)))
