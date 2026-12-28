import sys,copy; sys.path[:0]=['/tmp/fix/e']
import cases53 as c
CASES={'budget':dict(c.CASES['inl_const'],what='limit of two constants for the whole program; Y gets one more',config={'cafMemo':{'hoist':{'maxHoists':2}}},edit=[('Y','List.sum (K.small n)','List.sum (K.small n) + List.sum [ 5, 6, 7, 8 ]')])}
