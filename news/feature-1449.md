`filterx`: Lowered the CPU cost of FilterX evaluation by inlining the access to the evaluation context, which happens
many times per message.
