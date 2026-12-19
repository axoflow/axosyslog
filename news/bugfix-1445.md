`format-json`, `json-parser()`, `kv-parser()`: honour input lengths and skip empty names

format-json no longer crashes on names emptied by rekey transforms;
json-parser()/kv-parser() now honour input lengths.
