# VIEngine vehicle research for 1.0.2.1

Each hash resolved once at the expected relative address in the local executable. This checks registration only. It does not prove a signature or gameplay effect. Resolve by hash at runtime, never call a stored RVA. No ScriptHook dependency.

The s9 replication code reads the seat occupant and contact flag. s10 reads horn, siren and station on the driver and applies the reported state to nearby copies. On the selected game script thread, driver lighting follows the three monitored native setters and client Lua. Internal changes that bypass those setters cannot be observed. With launcher logs enabled the driver also records changes to raw headlight state and tuned station. Runtime behavior remains untested. Test on a locally owned vehicle first, then on a remote copy. Never accept native handles from another machine.

- Seats use a vehicle handle and signed seat index (-1, 0, 1, 2). Check the returned ped and vacancy separately.
- A contact flag does not identify a target or measure force. Never turn it into a damage request.
- Radio candidates read a station hash from an entity. Compare tuned and current values during transitions. Candidate change arguments are entity, station hash, true, false. Do not mix station indices with hashes.
- Lights need a round trip test of headlight state, forced off (1), on (2), and high beam. The two flag readers need verified keys.
- Indicator candidate takes vehicle, side (0 right, 1 left), enabled. Both sides can be commanded together. Direct readback remains unresolved.
- Horn input is read on a ped. Duration units and stop behavior on a vehicle need testing.
- Compare siren on/off with actual sound and lights. Avoid the emergency state variant until its arguments are known.

| Native candidate | Hash | Handler RVA |
|---|---|---|
| AUDIO::GET_PLAYER_RADIO_STATION_INDEX | 0x3F95236C1750883B | 0x04BF4920 |
| AUDIO::_CHANGE_ENTITY_RADIO_STATION | 0xBB4785FF35F169D8 | 0x04BF27C0 |
| AUDIO::_GET_ENTITY_RADIO_STATION | 0x383462BD52AD0E50 | 0x04BF40D0 |
| AUDIO::_GET_ENTITY_TUNED_RADIO_STATION | 0x54A9D57ABE784094 | 0x04BF4140 |
| AUDIO::_GET_VEHICLE_RADIO_STATION_INDEX | 0x33D8038EC5429B60 | 0x04BF50E0 |
| ENTITY::GET_COLLISION_NORMAL_OF_LAST_HIT_FOR_ENTITY | 0xC4BEC4FE44FB40C6 | 0x03C09060 |
| ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING | 0x38B06F0020E78AE1 | 0x03C0D360 |
| PED::_IS_PED_PRESSING_HORN | 0x379EC409C764E2E7 | 0x04BD1390 |
| VEHICLE::GET_PED_IN_VEHICLE_SEAT | 0x8F49AC9944BF22DD | 0x04A85110 |
| VEHICLE::IS_VEHICLE_SEAT_FREE | 0x355B131B1FAD3E4E | 0x04A8A720 |
| VEHICLE::IS_VEHICLE_SIREN_ON | 0x2BD8340A7E0612F6 | 0x04A8A7E0 |
| VEHICLE::SET_VEHICLE_FULLBEAM | 0x9408EC238C9C66B2 | 0x04A93480 |
| VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS | 0x1561A233A564614A | 0x04A938A0 |
| VEHICLE::SET_VEHICLE_LIGHTS | 0x6AD351829D60F5F1 | 0x04A93C10 |
| VEHICLE::SET_VEHICLE_SIREN | 0xBF8DB1700AE93DC1 | 0x04A94660 |
| VEHICLE::_GET_HEADLIGHT_STATE | 0x869C1F4818C690F1 | 0x04A83380 |
| VEHICLE::_GET_LIGHTS_FLAG | 0x4D649D5A69C1BD17 | 0x04A83F10 |
| VEHICLE::_GET_LIGHTS_STATE | 0x67AB7A0838693A63 | 0x04A83F70 |
| VEHICLE::_PLAY_VEHICLE_HORN_FOR_DURATION | 0x73018455AC002583 | 0x04A8C540 |
| VEHICLE::_SET_EMERGENCY_VEHICLE_SIREN_STATE | 0x23E82748BCEE97B8 | 0x04A8F360 |
| VEHICLE::_STOP_VEHICLE_HORN | 0xF11E7CCD193A47CC | 0x04A95A40 |

Sources checked against local registration data include the [VISE profile](https://github.com/letilav0/VISE/blob/main/profiles/natives.1.0.2.1.json), [radio research](https://github.com/letilav0/VISE/blob/main/docs/re-deep/explosions-radio-weapons-1.0.2.1.md) and [vehicle catalogue](https://github.com/ragetools/vi-natives/tree/main/natives/VEHICLE).
