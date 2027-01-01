#!/bin/sh
# Writes looks.blood from the files in looks/: Blood cannot take a file into a program by itself yet.
cd "$(dirname "$0")" || exit 1
{
  echo 'namespace visuals'
  echo
  echo '// Made by embed.sh from looks/*.wgsl. Change those, not this.'
  echo
  echo '/// A visual that comes with the library.'
  echo 'pub struct Built { pub id: str, pub source: str }'
  echo
  echo '/// What `vis new` writes, with NAME for its name.'
  printf 'pub const STARTER: str = r#"'; cat looks/starter.wgsl; echo '"#'
  for id in light-show melt tunnel blocks minimal mercury night-city echo; do
    [ -f "looks/$id.wgsl" ] || continue
    echo; printf 'priv const %s: str = r#"' "$(echo $id | tr 'a-z-' 'A-Z_')"; cat "looks/$id.wgsl"; echo '"#'
  done
  echo
  echo '/// The visuals that come with the library.'
  echo 'pub fn looks() -> Vec<Built> {'
  echo '    ['
  for id in light-show melt tunnel blocks minimal mercury night-city echo; do
    [ -f "looks/$id.wgsl" ] && echo "        Built { id: \"$id\", source: $(echo $id | tr 'a-z-' 'A-Z_') },"
  done
  echo '    ]'
  echo '}'
  echo
  echo '/// The text of one of them.'
  echo 'pub fn built_in(id: str) -> Option<str> {'
  echo '    for l in looks() { if l.id == id { return .Some(l.source.clone()) } }'
  echo '    .None'
  echo '}'
} > looks.blood
