let saved: GameObject | undefined

function check(condition: boolean, message: string): asserts condition {
  if (!condition) throw new Error(message)
}

function rejects(action: () => unknown, diagnostic: string): void {
  try {
    action()
  } catch (error) {
    check(error instanceof Error && error.message.includes(diagnostic), diagnostic)
    return
  }
  throw new Error(`Expected ${diagnostic}`)
}

export function on_update(entity: GameObject, step: number): void {
  if (step === 1) {
    check(saved !== undefined, "missing saved reference")
    const expired = saved
    rejects(() => expired.object_name, "ARP_TS_EXPIRED")
    return
  }
  if (step === 2) {
    for (;;) { /* The host must interrupt this callback. */ }
  }

  check(entity.object_id() === 9007199254740993n, "uint64 precision lost")
  check(!entity.remove_component(18446744073709551615n), "uint64 max must reach the native call")
  rejects(() => entity.remove_component(18446744073709551616n), "ARP_TS_ARGUMENT")
  rejects(() => entity.remove_component(-1n), "ARP_TS_ARGUMENT")
  const parent = entity.parent_object()
  check(parent !== null && parent.object_id() === 1n, "expected parent reference")
  check(entity.child_at(0) === null, "expected an explicitly nullable result")
  rejects(() => entity.child_at(-1), "ARP_TS_ARGUMENT")
  rejects(() => entity.child_at(0x100000000), "ARP_TS_ARGUMENT")
  const detached = entity.object_id
  rejects(() => detached(), "ARP_TS_RECEIVER")
  check(entity.is_active(), "initial active state")
  check(entity.set_active(false) === undefined && !entity.is_active(), "void and boolean mapping")
  entity.object_name = "反射\0TS"
  check(entity.object_name === "反射\0TS", "UTF-8 with embedded null")
  // @ts-expect-error Check the generated declaration rejects the wrong argument type.
  rejects(() => entity.set_object_name(42), "ARP_TS_ARGUMENT")

  const pose = entity.local_transform
  pose.set_translation(7, 8, 9)
  check(entity.local_transform.translation.x === 0, "value copied into TypeScript")
  const vector = pose.translation
  const setX = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(vector), "x")?.set
  check(setX !== undefined, "expected a reflected property setter")
  rejects(() => Reflect.apply(setX, vector, []), "ARP_TS_ARGUMENT")
  vector.x = 10
  check(pose.translation.x === 7, "property must return an independent value")
  pose.translation = vector
  rejects(() => pose.set_translation(Infinity, 0, 0), "ARP_TS_ARGUMENT")
  entity.local_transform = pose
  check(entity.local_transform.translation.x === 10, "reflected setter did not write back")
  saved = entity
}
