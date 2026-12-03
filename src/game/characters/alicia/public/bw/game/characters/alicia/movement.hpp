#ifndef BW_GAME_CHARACTERS_ALICIA_MOVEMENT_HPP
#define BW_GAME_CHARACTERS_ALICIA_MOVEMENT_HPP

#include "bw/characters/character_movement.hpp"

// Responsibility: the values Alicia's movement runs on
// (bw/characters/character_movement.hpp). Her place is the centre of her
// capsule's lower hemisphere, kBodyBelowPlace above the floor
// (alicia/view.hpp), which is her capsule's radius. Each value says where
// it comes from: read from the shipped game, measured from her clips, or a
// reference default standing in where no game value was found.
//
// Values read from the shipped game:
//   radius 0.4 m and standing height 1.7 m (half height 0.85 m): the
//     witch/actor/pw0/body record at +0x2c and +0x24, which the player
//     factory stores at actor +0x124c (recovered 0x45b526, 0x5fe125;
//     research/recovered-b8ec8c2 player-collision-boundary.md).
//   walkable_floor_z 0.6946584: the cosine the contact classifier stores,
//     cos(0.8028514385223389) of the double at 0x851078 (0x5f44e0), 46
//     degrees.
//   gravity 9.8 m/s2: the gravity global at 0x9775ec.
//   turn_rate_degrees 1440: the controller's turn toward a facing target,
//     25.1327419281 rad/s (recovered 0x6991f0), taken for the player's
//     turn toward the stick's direction and, with input locomotion, toward
//     her acceleration (orient_to_movement on).
// Values measured from her clips (alicia/locomotion.hpp, kWalkSpeed and
// kRunSpeed: each clip's root displacement from its first frame to its end
// frame over its duration, end / rate):
//   max_walk_speed 5.01085401 m/s: the dash clip's speed, the most full
//     input reaches. These are the clips' nominal speeds, not a recovered
//     controller constant.
// Reference defaults, no game value found in the read of the game's
// movement and controller contracts in this tree (the movement header
// above and characters.md); the read ends there by the user's word, with
// no executable read, and these stand in for the game's:
//   max_step_height 0.45 m: no step height of the game's was found (the
//     read ended at 0x6030d0's support policy, open); the character
//     movement's default rise stands in for it.
//   max_acceleration 20.48 m/s2 and braking_deceleration 20.48 m/s2.
//   ground_friction 8 per second, braking_friction_factor 2,
//     braking_substep_seconds 1/33.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:689
// (MaxStepHeight 45), 678 (GroundFriction 8), 733-736 (MaxAcceleration 2048,
// BrakingFrictionFactor 2, BrakingSubStepTime 1/33, BrakingDecelerationWalking equal to
// MaxAcceleration), 100 (BRAKE_TO_STOP_VELOCITY 10, characters::kBrakeToStopSpeed): the
// reference defaults above, centimetres converted to metres. RotationRate 360 (681) is not
// used: her turn rate is the game's.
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
