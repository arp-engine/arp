export function on_update(entity: GameObject, dt: number): void {
  const pose = entity.local_transform
  pose.set_translation(pose.translation.x + dt * 2, 1, 0)
  entity.local_transform = pose
  entity.object_name = `TS mover #${entity.object_id()}`
}
