#!/usr/bin/env python3
# Forja SX2 (569 in the app): makes ps4/vm/assets/jugadores.ini, how many can play each game (ps4/vm/ForjaJugadores.h), from the titles below
# and the serials of bin/resources/GameIndex.yaml.   python -X utf8 tools/en_linea/jugadores.py
import re, unicodedata
from pathlib import Path

RAIZ = Path(__file__).resolve().parents[2]
SALIDA = RAIZ / 'ps4/vm/assets/jugadores.ini'

# Three or more, with the multitap: Wikipedia, "PlayStation Multitap" (CC BY-SA 4.0). Forja's rooms are for four at most.
CUATRO = '''ATV Offroad Fury|ATV Offroad Fury 2|ATV Offroad Fury 3|ATV Offroad Fury 4|Crash Nitro Kart|Champions of Norrath|
Champions - Return to Arms|Dead or Alive 2|Def Jam Vendetta|Def Jam - Fight for NY|Digimon Rumble Arena 2|Digimon World 4|
F1 Championship Season 2000|Gauntlet - Dark Legacy|DreamWorks Kung Fu Panda|Looney Tunes - Space Race|Marvel Super Hero Squad|
Marvel - Ultimate Alliance|Mashed - Drive to Survive|Mashed - Fully Loaded|Monopoly Party|Nicktoons Unite!|Pac-Man Fever|
Ratchet & Clank - Up Your Arsenal|Ratchet & Clank 3|Ratchet - Deadlocked|Ratchet - Gladiator|Rayman M|Rayman Arena|Rayman Raving Rabbids|
Sega Classics Collection|Sega Superstars Tennis|The Simpsons - Hit & Run|Samurai Warriors 2|Shrek 2|Shrek SuperSlam|Sonic Riders|
Sonic Riders - Zero Gravity|Nickelodeon SpongeBob SquarePants - Lights, Camera, Pants!|The Grim Adventures of Billy & Mandy|
Tekken Tag Tournament|TimeSplitters|TimeSplitters 2|TimeSplitters - Future Perfect|Twisted Metal - Black|Bombastic|
Risk - Global Domination|WWE SmackDown! Shut Your Mouth|WWE SmackDown! Here Comes the Pain|WWE SmackDown! vs. Raw|
WWE SmackDown! vs. Raw 2006|WWE SmackDown vs. Raw 2007|WWE SmackDown vs. Raw 2008|WWE SmackDown vs. Raw 2009|
WWE SmackDown vs. Raw 2010|WWE SmackDown vs. Raw 2011|FIFA Soccer 2005|FIFA Football 2005|WWF SmackDown! Just Bring It|
Downhill Domination|Tales of the Abyss'''

# By serial, seen in the lab with the controllers in the game: they go over the titles.
VISTOS = {'SLES-51511': 4, 'SLES-52202': 4, 'SLUS-21386': 4,
          'SLES-54156': 2, 'SLUS-21978': 2, 'SLUS-21678': 2, 'SLES-54974': 2, 'SLES-53559': 2, 'SLUS-21215': 2, 'SLUS-20946': 2,
          'SLES-53886': 1, 'SLUS-21269': 1, 'SCES-53326': 1, 'SCES-54206': 1, 'SLES-53702': 1, 'SLUS-20903': 1, 'SLES-51885': 1}


def llano(t):
    t = unicodedata.normalize('NFKD', t).encode('ascii', 'ignore').decode().lower()
    t = re.sub(r'\[.*?\]|\(.*?\)', ' ', t).replace('&', ' and ')
    t = re.sub(r'\b(the|disc \d+)\b', ' ', t)
    return ' '.join(re.findall(r'[a-z0-9]+', t))


busco = {llano(t) for t in CUATRO.replace('\n', '').split('|')}
todos, hallados = {}, set()
serie = None
for linea in (RAIZ / 'bin/resources/GameIndex.yaml').read_text(encoding='utf-8').splitlines():
    if m := re.match(r'([A-Z]{4}-\d{5}):', linea):
        serie = m[1]
    elif serie and (m := re.match(r'  name(?:-en)?: "(.*?)"', linea)):
        if (n := llano(m[1])) in busco:
            todos[serie] = 4
            hallados.add(n)
todos.update(VISTOS)
texto = '''; Forja SX2: how many can play each game in one console, for the rooms of "En linea" and the multitap (SERIAL PLAYERS; 4: three or more).
; A game that isn't here is for two, or for four when it asks for a multitap (ps4/vm/ForjaJugadores.h).
; The games for three or more are from Wikipedia, "PlayStation Multitap" (https://en.wikipedia.org/wiki/PlayStation_Multitap), CC BY-SA 4.0
; (https://creativecommons.org/licenses/by-sa/4.0/). Changed: titles turned into serials, and some games added or corrected by Forja SX2.
; This list is under that license too. Made by tools/en_linea/jugadores.py.
''' + ''.join(f'{s} {n}\n' for s, n in sorted(todos.items()))
SALIDA.write_text(texto, encoding='utf-8', newline='\n')
print(f'{len(todos)} series, {len(hallados)} de {len(busco)} titulos. Sin serie:', sorted(busco - hallados))
