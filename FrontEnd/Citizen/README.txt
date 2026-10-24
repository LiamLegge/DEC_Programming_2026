This front end is meant to interface with the general public through a webapp

Web app would have the following workflow

1. User logs onto website
2. User selects calculate path
3. App requests user location from browser
4. user confirms
5. if wrong user manually drops pin
6. app returns node sequence to escape (path)
7. app updates route when a new node in the sequence is reached

Architecture
1. https frontend
2. assume api connection exists (promise)
3. google api for presentation

Inputs:
1. Location (manual and automatic)
2. Car type (select from drop down)
3. Shelter need, tent availability and capacity, and open vehicle seats

Outputs: 
1. Node sequence
2. google map route if possible

The route request sends the evacuation preferences along with the location and
vehicle type. A positive open-seat count also sends the current location as the
muster point and places it first in the displayed route sequence. Tent capacity
is required only when the user selects that they have a tent.