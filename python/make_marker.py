"""Writes marker_id0.png: a printable ArUco marker (DICT_4X4_50, id 0) with a white quiet zone.

Print it at 100% scale on matte paper, stick it FLAT on the table, then measure the
BLACK square with a ruler and put that size (in metres) in MARKER_SIZE_M in phone_sender.py.
"""
import cv2
import numpy as np

dictionary = cv2.aruco.getPredefinedDictionary(cv2.aruco.DICT_4X4_50)
marker = cv2.aruco.generateImageMarker(dictionary, 0, 800)
sheet = np.full((1000, 1000), 255, np.uint8)
sheet[100:900, 100:900] = marker
cv2.imwrite("marker_id0.png", sheet)
print("Wrote marker_id0.png")
