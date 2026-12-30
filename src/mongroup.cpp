#include "mongroup.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>
#include <set>
#include <ranges>
#include <utility>

#include "action_time_scale.h"
#include "assign.h"
#include "calendar.h"
#include "debug.h"
#include "generic_factory.h"
#include "generic_readers.h"
#include "json.h"
#include "mtype.h"
#include "options.h"
#include "rng.h"
#include "string_id.h"
#include "type_id_implement.h"
#include "flag.h"

namespace
{
// Default id & alias name, legacy id name is `name`
generic_factory<MonsterGroup> all_monster_groups( "Monster Groups", "id", "alias", "name" );
std::unordered_set<std::string> monster_blacklist;
std::unordered_set<std::string> monster_whitelist;
std::unordered_set<std::string> monster_categories_blacklist;
std::unordered_set<std::string> monster_categories_whitelist;
bool monster_whitelist_is_exclusive = false;
} // namespace

IMPLEMENT_STRING_AND_INT_IDS( MonsterGroup, all_monster_groups );

bool mongroup::is_safe() const
{
    return type.obj().is_safe;
}

bool mongroup::empty() const
{
    return population <= 0 && monsters.empty();
}

void mongroup::clear()
{
    population = 0;
    monsters.clear();
}

namespace
{
// A parent may include the same subgroup twice. Guard only the current recursion path.
struct group_path {
    const MonsterGroup &group;
    const group_path *parent;

    bool contains( const MonsterGroup &candidate ) const {
        for( auto node = this; node; node = node->parent ) {
            if( &node->group == &candidate ) {
                return true;
            }
        }
        return false;
    }
};

auto group_average_speed( const MonsterGroup &group, const group_path *parent ) -> float
{
    if( parent && parent->contains( group ) ) {
        return 0;
    }
    if( group.freq_total <= 0 ) {
        return group.defaultMonster.is_null() ? 0 : group.defaultMonster.obj().speed;
    }
    const group_path path{ group, parent };
    auto remaining = group.freq_total;
    float speed = 0;
    for( const auto &entry : group.monsters ) {
        const int frequency = std::clamp( entry.frequency, 0, remaining );
        if( !entry.monster_group.is_null() && entry.monster_group.is_valid() ) {
            speed += frequency * group_average_speed( entry.monster_group.obj(), &path );
        } else if( !entry.name.is_null() ) {
            speed += static_cast<float>( frequency ) * entry.name.obj().speed;
        }
        remaining -= frequency;
        if( remaining == 0 ) {
            break;
        }
    }
    if( remaining > 0 && !group.defaultMonster.is_null() ) {
        speed += static_cast<float>( remaining ) * group.defaultMonster.obj().speed;
    }
    return speed / group.freq_total;
}
} // namespace

float mongroup::avg_speed() const
{
    float avg_speed = 0;
    if( monsters.empty() ) {
        avg_speed = group_average_speed( type.obj(), nullptr );
    } else {
        for( auto &it : monsters ) {
            avg_speed += it.type->speed;
        }
        avg_speed /= monsters.size();
    }
    return static_cast<float>( action_time_scale::scaled_overmap_horde_speed( avg_speed ) );
}

const MonsterGroup &MonsterGroupManager::GetUpgradedMonsterGroup( const mongroup_id &group )
{
    const MonsterGroup *groupptr = &group.obj();
    const auto factor = get_option<float>( "MONSTER_UPGRADE_FACTOR" );
    if( factor > 0 ) {
        const auto age = calendar::turn - time_point( calendar::start_of_cataclysm );
        std::set<const MonsterGroup *> visited;
        while( groupptr->replace_monster_group && groupptr->new_monster_group.is_valid() &&
               visited.insert( groupptr ).second &&
               age > groupptr->monster_group_time * factor ) {
            groupptr = &groupptr->new_monster_group.obj();
        }
    }
    return *groupptr;
}

namespace
{
void set_evolved_montype( const MonsterGroup &group, mtype_id &montype )
{
    int count = 0;
    while( count < group.evolve_repeat ) {
        if( rng( 1, 100 ) <= group.evolve_chance ) {
            const auto next = montype->upgrade_into ? montype->upgrade_into :
                              MonsterGroupManager::GetRandomMonsterFromGroup( montype->upgrade_group );
            if( next.is_null() || MonsterGroupManager::monster_is_blacklisted( next ) ) {
                break;
            }
            montype = next;
        }
        count++;
    }
}
template<typename Visitor>
bool visit_group_monsters( const MonsterGroup &group, const group_path *parent, Visitor &visit )
{
    if( parent && parent->contains( group ) ) {
        return false;
    }
    const group_path path{ group, parent };
    if( !group.defaultMonster.is_null() && visit( group.defaultMonster ) ) {
        return true;
    }
    for( const auto &entry : group.monsters ) {
        if( !entry.name.is_null() ) {
            if( visit( entry.name ) ) {
                return true;
            }
        } else if( !entry.monster_group.is_null() && entry.monster_group.is_valid() &&
                   visit_group_monsters( entry.monster_group.obj(), &path, visit ) ) {
            return true;
        }
    }
    return false;
}

//Quantity is adjusted directly as a side effect of this function
std::vector<MonsterGroupResult> roll_group(
    const mongroup_id &group_name, int *quantity, bool use_pack_size, const group_path *parent )
{
    if( !group_name.is_valid() ) {
        return {};
    }
    const auto &group = MonsterGroupManager::GetUpgradedMonsterGroup( group_name );
    if( parent && parent->contains( group ) ) {
        return {};
    }
    const group_path path{ group, parent };
    int spawn_chance = group.freq_total > 0 ? rng( 1, group.freq_total ) : 1;
    //Our spawn details specify, by default, a single instance of the default monster
    std::vector<MonsterGroupResult> spawn_details;

    bool monster_found = false;
    // Loop invariant values
    const time_point sunset = ::sunset( calendar::turn );
    const time_point sunrise = ::sunrise( calendar::turn );
    const season_type season = season_of_year( calendar::turn );
    // Step through spawn definitions from the monster group until one is found or
    for( auto it = group.monsters.begin(); it != group.monsters.end() && !monster_found; ++it ) {
        // There's a lot of conditions to work through to see if this spawn definition is valid
        bool valid_entry = true;
        //Insure that the time is not before the spawn first appears or after it stops appearing
        valid_entry = valid_entry && ( calendar::start_of_cataclysm + it->starts < calendar::turn );
        valid_entry = valid_entry && ( it->lasts_forever() ||
                                       calendar::start_of_cataclysm + it->ends > calendar::turn );

        std::vector<std::pair<time_point, time_point> > valid_times_of_day;
        bool season_limited = false;
        bool season_matched = false;
        //Collect the various spawn conditions, and then insure they are met appropriately
        for( auto &elem : it->conditions ) {
            //Collect valid time of day ranges
            if( elem == "DAY" || elem == "NIGHT" || elem == "DUSK" || elem == "DAWN" ) {
                if( elem == "DAY" ) {
                    valid_times_of_day.emplace_back( sunrise, sunset );
                } else if( elem == "NIGHT" ) {
                    valid_times_of_day.emplace_back( sunset, sunrise );
                } else if( elem == "DUSK" ) {
                    valid_times_of_day.emplace_back( sunset - 1_hours, sunset + 1_hours );
                } else if( elem == "DAWN" ) {
                    valid_times_of_day.emplace_back( sunrise - 1_hours, sunrise + 1_hours );
                }
            }

            //If we have any seasons listed, we know to limit by season, and if any season matches this season, we are good to spawn
            if( elem == "SUMMER" || elem == "WINTER" || elem == "SPRING" || elem == "AUTUMN" ) {
                season_limited = true;
                if( ( season == SUMMER && elem == "SUMMER" ) ||
                    ( season == WINTER && elem == "WINTER" ) ||
                    ( season == SPRING && elem == "SPRING" ) ||
                    ( season == AUTUMN && elem == "AUTUMN" ) ) {
                    season_matched = true;
                }
            }
        }

        //Make sure the current time of day is within one of the valid time ranges for this spawn
        const bool is_valid_time_of_day = valid_times_of_day.empty() ||
        std::ranges::any_of( valid_times_of_day, []( const auto &range ) {
            const auto &[start, end] = range;
            if( start > end ) { // Night spans midnight.
                return calendar::turn > start || calendar::turn < end;
            }
            return calendar::turn > start && calendar::turn < end;
        } );
        if( !is_valid_time_of_day ) {
            valid_entry = false;
        }

        //If we are limited by season, make sure we matched a season
        if( season_limited && !season_matched ) {
            valid_entry = false;
        }

        const int pack_size = use_pack_size ||
                              it->pack_maximum > 1 ? rng( it->pack_minimum, it->pack_maximum ) : 1;
        //If the entry was valid, check to see if we actually spawn it
        if( valid_entry ) {
            //If the monsters frequency is greater than the spawn_chance, select this spawn rule
            if( it->frequency >= spawn_chance ) {
                if( !it->name.is_null() ) {
                    auto montype = it->name;
                    set_evolved_montype( group, montype );
                    spawn_details.push_back( MonsterGroupResult( montype, pack_size ) );
                    //And if a quantity pointer with remaining value was passed, will modify the external value as a side effect
                    //We will reduce it by the spawn rule's cost multiplier
                    if( quantity ) {
                        *quantity -= std::max( 1, it->cost_multiplier * spawn_details.back().pack_size );
                    }
                    monster_found = true;
                } else {
                    for( int i = 0; i < pack_size; i++ ) {
                        std::vector<MonsterGroupResult> tmp_grp =
                            roll_group( it->monster_group, quantity, false, &path );
                        spawn_details.insert( spawn_details.end(), tmp_grp.begin(), tmp_grp.end() );
                    }
                    monster_found = true;
                }
                //Otherwise, subtract the frequency from spawn result for the next loop around
            } else {
                spawn_chance -= it->frequency;
            }
        }
    }

    if( spawn_details.empty() && group.defaultMonster != mtype_id::NULL_ID() ) {
        auto montype = group.defaultMonster;
        set_evolved_montype( group, montype );
        spawn_details = { MonsterGroupResult( montype, 1 ) };
        if( quantity ) {
            --*quantity;
        }
    }

    return spawn_details;
}

} // namespace

std::vector<MonsterGroupResult> MonsterGroupManager::GetResultFromGroup(
    const mongroup_id &group, int *quantity, bool use_pack_size, bool from_subgroup )
{
    const int before = quantity ? *quantity : 0;
    auto result = roll_group( group, quantity, use_pack_size, nullptr );
    if( quantity && !from_subgroup && *quantity == before ) {
        --*quantity;
    }
    return result;
}

bool MonsterGroup::IsMonsterInGroup( const mtype_id &mtypeid ) const
{
    auto matches = [&]( const mtype_id &id ) { return id == mtypeid; };
    return visit_group_monsters( *this, nullptr, matches );
}

bool MonsterGroupManager::IsMonsterInGroup( const mongroup_id &group, const mtype_id &monster )
{
    return group.obj().IsMonsterInGroup( monster );
}

const mongroup_id &MonsterGroupManager::Monster2Group( const mtype_id &monster )
{
    for( const auto &g : MonsterGroup::get_all() ) {
        if( g.IsMonsterInGroup( monster ) ) {
            return g.id;
        }
    }
    return mongroup_id::NULL_ID();
}

std::vector<mtype_id> MonsterGroupManager::GetMonstersFromGroup( const mongroup_id &group )
{
    const MonsterGroup &g = group.obj();

    std::vector<mtype_id> monsters;

    auto collect = [&]( const mtype_id &id ) {
        monsters.push_back( id );
        return false;
    };
    visit_group_monsters( g, nullptr, collect );
    return monsters;
}

bool MonsterGroupManager::isValidMonsterGroup( const mongroup_id &group )
{
    return group.is_valid();
}

const MonsterGroup &MonsterGroupManager::GetMonsterGroup( const mongroup_id &group )
{
    if( group.is_valid() ) {
        return group.obj();
    } else {
        debugmsg( "Unable to get the group '%s'", group.c_str() );
        // Return a valid group instead of crashing, with the null-monster so it
        // Is ignored while spawning.
        return mongroup_id::NULL_ID().obj();
    }
}

auto MonsterGroupManager::get_all_group_ids() -> std::vector<mongroup_id>
{
    return MonsterGroup::get_all()
    | std::views::transform( []( const MonsterGroup & group ) { return group.id; } )
    | std::ranges::to<std::vector<mongroup_id>>();
}

void MonsterGroupManager::LoadMonsterBlacklist( const JsonObject &jo )
{
    add_array_to_set( monster_blacklist, jo, "monsters" );
    add_array_to_set( monster_categories_blacklist, jo, "categories" );
}

void MonsterGroupManager::LoadMonsterWhitelist( const JsonObject &jo )
{
    if( jo.has_string( "mode" ) && jo.get_string( "mode" ) == "EXCLUSIVE" ) {
        monster_whitelist_is_exclusive = true;
    }
    add_array_to_set( monster_whitelist, jo, "monsters" );
    add_array_to_set( monster_categories_whitelist, jo, "categories" );
}

bool MonsterGroupManager::monster_is_blacklisted( const mtype_id &m )
{
    if( monster_whitelist.contains( m.str() ) ) {
        return false;
    }
    const mtype &mt = m.obj();
    for( const auto &elem : monster_categories_whitelist ) {
        if( mt.categories.contains( elem ) ) {
            return false;
        }
    }
    for( const auto &elem : monster_categories_blacklist ) {
        if( mt.categories.contains( elem ) ) {
            return true;
        }
    }
    if( monster_blacklist.contains( m.str() ) ) {
        return true;
    }
    // Return true if the whitelist mode is exclusive and either whitelist is populated.
    return monster_whitelist_is_exclusive &&
           ( !monster_whitelist.empty() || !monster_categories_whitelist.empty() );
}

namespace
{
class mongroup_time_reader : public generic_typed_reader<mongroup_time_reader>
{
    public:
        time_duration get_next( JsonIn &jin ) const {
            if( jin.test_int() ) {
                return 1_hours * jin.get_int();
            } else {
                return read_from_json_string<time_duration>( jin, time_duration::units );
            }
        }
};

class mongroup_entry_reader : public generic_typed_reader<mongroup_entry_reader>
{
    public:
        bool override = false;
        MonsterGroupEntry get_next( JsonIn &jin ) const {
            float mon_upgrade_factor = get_option<float>( "MONSTER_UPGRADE_FACTOR" );

            MonsterGroupEntry entry;
            JsonObject jo = jin.get_object();
            if( jo.has_int( "weight" ) ) {
                mandatory( jo, false, "weight", entry.frequency );
                entry.uses_weight = true;
            } else {
                mandatory( jo, false, "freq", entry.frequency );
            }
            optional( jo, false, "monster", entry.name, mtype_id::NULL_ID() );
            optional( jo, false, "monster_group", entry.monster_group, mongroup_id::NULL_ID() );
            optional( jo, false, "cost_multiplier", entry.cost_multiplier, 1 );
            optional( jo, false, "starts", entry.starts, mongroup_time_reader(), 0_turns );
            optional( jo, false, "ends", entry.ends, mongroup_time_reader(), 0_turns );
            optional( jo, false, "conditions", entry.conditions, string_reader() );
            if( jo.has_array( "pack_size" ) ) {
                JsonArray packarr = jo.get_array( "pack_size" );
                entry.pack_minimum = packarr.next_int();
                entry.pack_maximum = packarr.next_int();
            }
            if( !entry.name.is_null() && !entry.monster_group.is_null() ) {
                jo.throw_error( "Monster group requires definition of only one of `monster` or `monster_group`" );
            }
            entry.starts *= mon_upgrade_factor;
            entry.ends *= mon_upgrade_factor;
            return entry;
        }

        template<typename C>
        void erase_next( JsonIn &jin, C &container ) const {
            JsonObject jo = jin.get_object();
            if( jo.has_string( "monster" ) ) {
                const mtype_id &id = mtype_id( jo.get_string( "monster" ) );
                reader_detail::handler<C>().erase_if( container, [&id]( const MonsterGroupEntry & e ) {
                    return e.name == id;
                } );
            }
            if( jo.has_string( "monster_group" ) ) {
                const mongroup_id &id = mongroup_id( jo.get_string( "monster_group" ) );
                reader_detail::handler<C>().erase_if( container, [&id]( const MonsterGroupEntry & e ) {
                    return e.monster_group == id;
                } );
            }
        }
        bool override_on_copy_from() const { return override; }
};
} // namespace

void MonsterGroup::load( const JsonObject &jo, const std::string & /*src*/ )
{
    const bool allow_override = jo.get_bool( "override", false );
    if( !was_loaded && id.is_valid() && !allow_override ) {
        *this = id.obj();
        was_loaded = true;
    }
    optional( jo, was_loaded, "is_animal", is_animal, false );
    optional( jo, was_loaded, "replacement_time", monster_group_time, 1_days );
    optional( jo, was_loaded, "evolve_chance", evolve_chance, 0 );
    optional( jo, was_loaded, "evolve_repeat", evolve_repeat, 0 );
    optional( jo, was_loaded, "is_safe", is_safe, false );
    int base = 0;
    int64_t adjusted_total = was_loaded ? freq_total : 1000;
    if( jo.read( "freq_total", base ) ) {
        base_frequency = base == 1000 ? std::nullopt : std::optional<int>( base );
    } else if( handle_proportional( jo, "freq_total", adjusted_total ) ||
               handle_relative( jo, "freq_total", adjusted_total ) ) {
        for( const auto &entry : monsters ) {
            if( entry.uses_weight ) {
                adjusted_total -= entry.frequency;
            }
        }
        if( !std::in_range<int>( adjusted_total ) ) {
            jo.throw_error( "Monster group base frequency exceeds the supported range" );
        }
        base_frequency = static_cast<int>( adjusted_total );
    }
    optional( jo, was_loaded, "replace_monster_group", replace_monster_group, false );
    optional( jo, was_loaded, "new_monster_group_id", new_monster_group, mongroup_id::NULL_ID() );

    // This means we use legacy freq based logic
    // Or legacy auto total, but needs to go down the legacy load route
    optional( jo, was_loaded, "default", defaultMonster, mtype_id::NULL_ID() );
    auto reader = mongroup_entry_reader();
    reader.override = allow_override;
    optional( jo, was_loaded, "monsters", monsters, reader );
    int64_t weights = 0;
    int64_t frequencies = 0;
    for( const auto &entry : monsters ) {
        if( entry.uses_weight ) {
            weights += entry.frequency;
        } else {
            frequencies += entry.frequency;
        }
    }
    const bool auto_total = jo.get_bool( "auto_total", false );
    const int64_t fixed = auto_total ? frequencies : base_frequency.value_or( weights > 0 ? 0 : 1000 );
    if( !std::in_range<int>( fixed ) || !std::in_range<int>( fixed + weights ) ) {
        jo.throw_error( "Monster group frequency total exceeds the supported range" );
    }
    if( auto_total ) {
        base_frequency = static_cast<int>( fixed );
    }
    freq_total = static_cast<int>( fixed + weights );
}

void MonsterGroup::load_monster_groups( const JsonObject &jo, const std::string &src )
{
    all_monster_groups.load( jo, src );
}

void MonsterGroup::reset()
{
    all_monster_groups.reset();
    monster_blacklist.clear();
    monster_whitelist.clear();
    monster_whitelist_is_exclusive = false;
    monster_categories_blacklist.clear();
    monster_categories_whitelist.clear();
}

void MonsterGroup::finalize()
{
    for( FreqDef::iterator c = monsters.begin(); c != monsters.end(); ) {
        if( !c->name.is_null() && MonsterGroupManager::monster_is_blacklisted( c->name ) ) {
            c = monsters.erase( c );
        } else {
            ++c;
        }
    }
    if( !defaultMonster.is_null() && MonsterGroupManager::monster_is_blacklisted( defaultMonster ) ) {
        defaultMonster = mtype_id::NULL_ID();
    }
}

void MonsterGroup::finalize_all()
{
    MonsterGroup null;
    null.id = mongroup_id::NULL_ID();
    null.defaultMonster = mtype_id::NULL_ID();
    all_monster_groups.insert( null );
    all_monster_groups.finalize();
    for( const auto &group : all_monster_groups.get_all() ) {
        const_cast<MonsterGroup &>( group ).finalize();
    }
}

const std::vector<MonsterGroup> &MonsterGroup::get_all()
{
    return all_monster_groups.get_all();
}

void MonsterGroup::check_consistency()
{
    for( auto &mtid : monster_whitelist ) {
        if( !mtype_id( mtid ).is_valid() ) {
            debugmsg( "monster on whitelist %s does not exist", mtid.c_str() );
        }
    }
    for( auto &mtid : monster_blacklist ) {
        if( !mtype_id( mtid ).is_valid() ) {
            debugmsg( "monster on blacklist %s does not exist", mtid.c_str() );
        }
    }
    all_monster_groups.check();
}

void MonsterGroup::check() const
{
    if( !defaultMonster.is_valid() && !defaultMonster.is_null() ) {
        debugmsg( "monster group %s has unknown non-null default monster %s", id.str(),
                  defaultMonster.str() );
    }
    for( const auto &mge : monsters ) {
        if( !mge.name.is_valid() && !mge.name.is_null() ) {
            // mon_null should not be valid here
            debugmsg( "monster group %s contains unknown monster %s", id.str(), mge.name.str() );
        }
        if( !mge.monster_group.is_valid() && !mge.monster_group.is_null() ) {
            // mon_null should not be valid here
            debugmsg( "monster group %s contains unknown monster group %s", id.str(), mge.monster_group.str() );
        }
    }

}
bool MonsterGroupManager::is_animal( const mongroup_id &group_name )
{
    const MonsterGroup *groupptr = &group_name.obj();
    return groupptr->is_animal;
}

const mtype_id &MonsterGroupManager::GetRandomMonsterFromGroup( const mongroup_id &group_name )
{
    return select_monster( group_name, monster_group_selection::spawn_frequency );
}

namespace
{
const MonsterGroupEntry *select_group_entry( const MonsterGroup &group, monster_group_selection mode )
{
    if( mode == monster_group_selection::most_frequent ) {
        const auto best = std::ranges::max_element( group.monsters, {}, &MonsterGroupEntry::frequency );
        return best != group.monsters.end() && best->frequency > 0 ? &*best : nullptr;
    }

    int64_t total = group.freq_total;
    if( mode == monster_group_selection::relative_weight ) {
        total = 0;
        for( const auto &entry : group.monsters ) {
            total += std::max( entry.frequency, 0 );
        }
    }
    if( total <= 0 ) {
        return nullptr;
    }
    int64_t roll = total <= std::numeric_limits<int>::max() ? rng( 1, static_cast<int>( total ) ) :
                   std::uniform_int_distribution<int64_t>( 1, total )( rng_get_engine() );
    for( const auto &entry : group.monsters ) {
        roll -= std::max( entry.frequency, 0 );
        if( roll <= 0 ) {
            return &entry;
        }
    }
    return nullptr;
}

const mtype_id &select_group_monster( const mongroup_id &id, monster_group_selection mode,
                                     const group_path *parent )
{
    if( id.is_null() || !id.is_valid() ) {
        return mtype_id::NULL_ID();
    }
    const auto &group = id.obj();
    if( parent && parent->contains( group ) ) {
        return mtype_id::NULL_ID();
    }
    const auto *entry = select_group_entry( group, mode );
    if( !entry ) {
        return group.defaultMonster;
    }
    if( entry->monster_group.is_null() ) {
        return entry->name;
    }
    const group_path path{ group, parent };
    return select_group_monster( entry->monster_group, mode, &path );
}
} // namespace

const mtype_id &MonsterGroupManager::select_monster( const mongroup_id &group_name,
        monster_group_selection mode )
{
    return select_group_monster( group_name, mode, nullptr );
}
