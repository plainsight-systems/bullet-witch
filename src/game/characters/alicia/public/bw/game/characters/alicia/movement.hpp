#ifndef BW_GAME_CHARACTERS_ALICIA_MOVEMENT_HPP
#define BW_GAME_CHARACTERS_ALICIA_MOVEMENT_HPP

#include "bw/characters/character_movement.hpp"

// Responsibility: the values Alicia's movement runs on
// (bw/characters/character_movement.hpp). Her place is the centre of her
// capsule's lower hemisphere, kBodyBelowPlace above the floor
// (alicia/view.hpp), which is her capsule's radius. Each value says where
// it comes from: the original game's values, measured from her clips, or a
// stand-in default where no value of the game's is known.
//
// The original game's values:
//   radius 0.4 m and standing height 1.7 m (half height 0.85 m): the
//     witch/actor/pw0/body record at +0x2c and +0x24.
//   walkable_floor_z 0.6946584: the cosine of the floor angle the contact
//     classifier keeps, cos(0.8028514385223389), 46 degrees.
//   gravity 9.8 m/s2.
//   turn_rate_degrees 1440: the controller's turn toward a facing target,
//     25.1327419281 rad/s, taken for the player's turn toward the stick's
//     direction and, with input locomotion, toward her acceleration
//     (orient_to_movement on).
// Values measured from her clips (alicia/locomotion.hpp, kWalkSpeed and
// kRunSpeed: each clip's root displacement from its first frame to its end
// frame over its duration, end / rate):
//   max_walk_speed 5.01085401 m/s: the dash clip's speed, the most full
//     input reaches. These are the clips' nominal speeds, not a controller
//     constant of the game's.
// Stand-in defaults, no value of the game's known:
//   max_step_height 0.45 m.
//   max_acceleration 20.48 m/s2 and braking_deceleration 20.48 m/s2.
//   ground_friction 8 per second, braking_friction_factor 2,
//     braking_substep_seconds 1/33.
namespace bw::game::alicia {

inline constexpr characters::CharacterMovementSettings kMovement{
    .radius = 0.4F,
    .half_height = 0.85F,
    .walkable_floor_z = 0.6946584F,
    .gravity = 9.8F,
    .max_step_height = 0.45F,
    .turn_rate_degrees = 1440.0F,
    .max_walk_speed = 5.01085401F,
    .max_acceleration = 20.48F,
    .braking_deceleration = 20.48F,
    .ground_friction = 8.0F,
    .braking_friction_factor = 2.0F,
    .braking_substep_seconds = 1.0F / 33.0F,
    .orient_to_movement = true,
};

} // namespace bw::game::alicia
#endif
