# Holding More Than One Timeslice
 
## Overview
 
Holding more than one timeslice at a time is straightforward. Add `window=2` to the input shared-memory (shm) parameters to hold two timeslices simultaneously (or set `window` to however many you need). You can then call `source->get()` twice in a row before you have to destroy the first timeslice. Example call:
 
```bash
./tsclient -i shm:fles_in?window=2
```
 
## Using more timeslices than the window allows
 
Suppose you want to hold two timeslices at the same time, but you set `window=1`. In that case, you can only consume one timeslice at a time. The first call to `get()` returns a timeslice as expected. If you call `get()` again without destroying the first timeslice, however, the second call blocks until the first one is destroyed, which can lead to a deadlock.
 
## Using fewer timeslices than the window allows
 
As far as I have seen so far, this is entirely unproblematic. Still, it is good practice to destroy the pointers as soon as you no longer need them: this frees up memory in the shared-memory segment so that the writer can continue writing data to it.
 
