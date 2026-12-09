`template`: Fixed multi-digit `${name}@N` references pointing at the wrong message of the correlation context

For example, `${MSG}@12` referred to the 14th message instead of the 13th. Indices too large to be valid now
expand to an empty string, like other out of range references.
