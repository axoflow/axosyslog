`logmsg`: Fixed a potential heap corruption when deserializing the tags of a corrupted or
tampered disk-buffer record. Also fixed a related bookkeeping inconsistency left behind
after reallocating an internal scratch buffer, and a scratch-buffer resource leak on the
rejected-input path.
