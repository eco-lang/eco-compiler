// A function whose parameters take more than 255 JVM slots is called with one Object[] (JvmSymbols.h).
// CHECK: direct: 740805
// CHECK: closure: 740805
// CHECK: partial: 740805
"builtin.module"() ({
  "func.func"() <{function_type = (i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64) -> (i64), sym_name = "wide", sym_visibility = "private"}> ({
  ^bb0(%arg0: i64, %arg1: i64, %arg2: i64, %arg3: i64, %arg4: i64, %arg5: i64, %arg6: i64, %arg7: i64, %arg8: i64, %arg9: i64, %arg10: i64, %arg11: i64, %arg12: i64, %arg13: i64, %arg14: i64, %arg15: i64, %arg16: i64, %arg17: i64, %arg18: i64, %arg19: i64, %arg20: i64, %arg21: i64, %arg22: i64, %arg23: i64, %arg24: i64, %arg25: i64, %arg26: i64, %arg27: i64, %arg28: i64, %arg29: i64, %arg30: i64, %arg31: i64, %arg32: i64, %arg33: i64, %arg34: i64, %arg35: i64, %arg36: i64, %arg37: i64, %arg38: i64, %arg39: i64, %arg40: i64, %arg41: i64, %arg42: i64, %arg43: i64, %arg44: i64, %arg45: i64, %arg46: i64, %arg47: i64, %arg48: i64, %arg49: i64, %arg50: i64, %arg51: i64, %arg52: i64, %arg53: i64, %arg54: i64, %arg55: i64, %arg56: i64, %arg57: i64, %arg58: i64, %arg59: i64, %arg60: i64, %arg61: i64, %arg62: i64, %arg63: i64, %arg64: i64, %arg65: i64, %arg66: i64, %arg67: i64, %arg68: i64, %arg69: i64, %arg70: i64, %arg71: i64, %arg72: i64, %arg73: i64, %arg74: i64, %arg75: i64, %arg76: i64, %arg77: i64, %arg78: i64, %arg79: i64, %arg80: i64, %arg81: i64, %arg82: i64, %arg83: i64, %arg84: i64, %arg85: i64, %arg86: i64, %arg87: i64, %arg88: i64, %arg89: i64, %arg90: i64, %arg91: i64, %arg92: i64, %arg93: i64, %arg94: i64, %arg95: i64, %arg96: i64, %arg97: i64, %arg98: i64, %arg99: i64, %arg100: i64, %arg101: i64, %arg102: i64, %arg103: i64, %arg104: i64, %arg105: i64, %arg106: i64, %arg107: i64, %arg108: i64, %arg109: i64, %arg110: i64, %arg111: i64, %arg112: i64, %arg113: i64, %arg114: i64, %arg115: i64, %arg116: i64, %arg117: i64, %arg118: i64, %arg119: i64, %arg120: i64, %arg121: i64, %arg122: i64, %arg123: i64, %arg124: i64, %arg125: i64, %arg126: i64, %arg127: i64, %arg128: i64, %arg129: i64):
    %v1 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v2 = "eco.int.mul"(%arg1, %v1) : (i64, i64) -> i64
    %v3 = "eco.int.add"(%arg0, %v2) : (i64, i64) -> i64
    %v4 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v5 = "eco.int.mul"(%arg2, %v4) : (i64, i64) -> i64
    %v6 = "eco.int.add"(%v3, %v5) : (i64, i64) -> i64
    %v7 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v8 = "eco.int.mul"(%arg3, %v7) : (i64, i64) -> i64
    %v9 = "eco.int.add"(%v6, %v8) : (i64, i64) -> i64
    %v10 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v11 = "eco.int.mul"(%arg4, %v10) : (i64, i64) -> i64
    %v12 = "eco.int.add"(%v9, %v11) : (i64, i64) -> i64
    %v13 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %v14 = "eco.int.mul"(%arg5, %v13) : (i64, i64) -> i64
    %v15 = "eco.int.add"(%v12, %v14) : (i64, i64) -> i64
    %v16 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v17 = "eco.int.mul"(%arg6, %v16) : (i64, i64) -> i64
    %v18 = "eco.int.add"(%v15, %v17) : (i64, i64) -> i64
    %v19 = "arith.constant"() <{value = 8 : i64}> : () -> i64
    %v20 = "eco.int.mul"(%arg7, %v19) : (i64, i64) -> i64
    %v21 = "eco.int.add"(%v18, %v20) : (i64, i64) -> i64
    %v22 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v23 = "eco.int.mul"(%arg8, %v22) : (i64, i64) -> i64
    %v24 = "eco.int.add"(%v21, %v23) : (i64, i64) -> i64
    %v25 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v26 = "eco.int.mul"(%arg9, %v25) : (i64, i64) -> i64
    %v27 = "eco.int.add"(%v24, %v26) : (i64, i64) -> i64
    %v28 = "arith.constant"() <{value = 11 : i64}> : () -> i64
    %v29 = "eco.int.mul"(%arg10, %v28) : (i64, i64) -> i64
    %v30 = "eco.int.add"(%v27, %v29) : (i64, i64) -> i64
    %v31 = "arith.constant"() <{value = 12 : i64}> : () -> i64
    %v32 = "eco.int.mul"(%arg11, %v31) : (i64, i64) -> i64
    %v33 = "eco.int.add"(%v30, %v32) : (i64, i64) -> i64
    %v34 = "arith.constant"() <{value = 13 : i64}> : () -> i64
    %v35 = "eco.int.mul"(%arg12, %v34) : (i64, i64) -> i64
    %v36 = "eco.int.add"(%v33, %v35) : (i64, i64) -> i64
    %v37 = "arith.constant"() <{value = 14 : i64}> : () -> i64
    %v38 = "eco.int.mul"(%arg13, %v37) : (i64, i64) -> i64
    %v39 = "eco.int.add"(%v36, %v38) : (i64, i64) -> i64
    %v40 = "arith.constant"() <{value = 15 : i64}> : () -> i64
    %v41 = "eco.int.mul"(%arg14, %v40) : (i64, i64) -> i64
    %v42 = "eco.int.add"(%v39, %v41) : (i64, i64) -> i64
    %v43 = "arith.constant"() <{value = 16 : i64}> : () -> i64
    %v44 = "eco.int.mul"(%arg15, %v43) : (i64, i64) -> i64
    %v45 = "eco.int.add"(%v42, %v44) : (i64, i64) -> i64
    %v46 = "arith.constant"() <{value = 17 : i64}> : () -> i64
    %v47 = "eco.int.mul"(%arg16, %v46) : (i64, i64) -> i64
    %v48 = "eco.int.add"(%v45, %v47) : (i64, i64) -> i64
    %v49 = "arith.constant"() <{value = 18 : i64}> : () -> i64
    %v50 = "eco.int.mul"(%arg17, %v49) : (i64, i64) -> i64
    %v51 = "eco.int.add"(%v48, %v50) : (i64, i64) -> i64
    %v52 = "arith.constant"() <{value = 19 : i64}> : () -> i64
    %v53 = "eco.int.mul"(%arg18, %v52) : (i64, i64) -> i64
    %v54 = "eco.int.add"(%v51, %v53) : (i64, i64) -> i64
    %v55 = "arith.constant"() <{value = 20 : i64}> : () -> i64
    %v56 = "eco.int.mul"(%arg19, %v55) : (i64, i64) -> i64
    %v57 = "eco.int.add"(%v54, %v56) : (i64, i64) -> i64
    %v58 = "arith.constant"() <{value = 21 : i64}> : () -> i64
    %v59 = "eco.int.mul"(%arg20, %v58) : (i64, i64) -> i64
    %v60 = "eco.int.add"(%v57, %v59) : (i64, i64) -> i64
    %v61 = "arith.constant"() <{value = 22 : i64}> : () -> i64
    %v62 = "eco.int.mul"(%arg21, %v61) : (i64, i64) -> i64
    %v63 = "eco.int.add"(%v60, %v62) : (i64, i64) -> i64
    %v64 = "arith.constant"() <{value = 23 : i64}> : () -> i64
    %v65 = "eco.int.mul"(%arg22, %v64) : (i64, i64) -> i64
    %v66 = "eco.int.add"(%v63, %v65) : (i64, i64) -> i64
    %v67 = "arith.constant"() <{value = 24 : i64}> : () -> i64
    %v68 = "eco.int.mul"(%arg23, %v67) : (i64, i64) -> i64
    %v69 = "eco.int.add"(%v66, %v68) : (i64, i64) -> i64
    %v70 = "arith.constant"() <{value = 25 : i64}> : () -> i64
    %v71 = "eco.int.mul"(%arg24, %v70) : (i64, i64) -> i64
    %v72 = "eco.int.add"(%v69, %v71) : (i64, i64) -> i64
    %v73 = "arith.constant"() <{value = 26 : i64}> : () -> i64
    %v74 = "eco.int.mul"(%arg25, %v73) : (i64, i64) -> i64
    %v75 = "eco.int.add"(%v72, %v74) : (i64, i64) -> i64
    %v76 = "arith.constant"() <{value = 27 : i64}> : () -> i64
    %v77 = "eco.int.mul"(%arg26, %v76) : (i64, i64) -> i64
    %v78 = "eco.int.add"(%v75, %v77) : (i64, i64) -> i64
    %v79 = "arith.constant"() <{value = 28 : i64}> : () -> i64
    %v80 = "eco.int.mul"(%arg27, %v79) : (i64, i64) -> i64
    %v81 = "eco.int.add"(%v78, %v80) : (i64, i64) -> i64
    %v82 = "arith.constant"() <{value = 29 : i64}> : () -> i64
    %v83 = "eco.int.mul"(%arg28, %v82) : (i64, i64) -> i64
    %v84 = "eco.int.add"(%v81, %v83) : (i64, i64) -> i64
    %v85 = "arith.constant"() <{value = 30 : i64}> : () -> i64
    %v86 = "eco.int.mul"(%arg29, %v85) : (i64, i64) -> i64
    %v87 = "eco.int.add"(%v84, %v86) : (i64, i64) -> i64
    %v88 = "arith.constant"() <{value = 31 : i64}> : () -> i64
    %v89 = "eco.int.mul"(%arg30, %v88) : (i64, i64) -> i64
    %v90 = "eco.int.add"(%v87, %v89) : (i64, i64) -> i64
    %v91 = "arith.constant"() <{value = 32 : i64}> : () -> i64
    %v92 = "eco.int.mul"(%arg31, %v91) : (i64, i64) -> i64
    %v93 = "eco.int.add"(%v90, %v92) : (i64, i64) -> i64
    %v94 = "arith.constant"() <{value = 33 : i64}> : () -> i64
    %v95 = "eco.int.mul"(%arg32, %v94) : (i64, i64) -> i64
    %v96 = "eco.int.add"(%v93, %v95) : (i64, i64) -> i64
    %v97 = "arith.constant"() <{value = 34 : i64}> : () -> i64
    %v98 = "eco.int.mul"(%arg33, %v97) : (i64, i64) -> i64
    %v99 = "eco.int.add"(%v96, %v98) : (i64, i64) -> i64
    %v100 = "arith.constant"() <{value = 35 : i64}> : () -> i64
    %v101 = "eco.int.mul"(%arg34, %v100) : (i64, i64) -> i64
    %v102 = "eco.int.add"(%v99, %v101) : (i64, i64) -> i64
    %v103 = "arith.constant"() <{value = 36 : i64}> : () -> i64
    %v104 = "eco.int.mul"(%arg35, %v103) : (i64, i64) -> i64
    %v105 = "eco.int.add"(%v102, %v104) : (i64, i64) -> i64
    %v106 = "arith.constant"() <{value = 37 : i64}> : () -> i64
    %v107 = "eco.int.mul"(%arg36, %v106) : (i64, i64) -> i64
    %v108 = "eco.int.add"(%v105, %v107) : (i64, i64) -> i64
    %v109 = "arith.constant"() <{value = 38 : i64}> : () -> i64
    %v110 = "eco.int.mul"(%arg37, %v109) : (i64, i64) -> i64
    %v111 = "eco.int.add"(%v108, %v110) : (i64, i64) -> i64
    %v112 = "arith.constant"() <{value = 39 : i64}> : () -> i64
    %v113 = "eco.int.mul"(%arg38, %v112) : (i64, i64) -> i64
    %v114 = "eco.int.add"(%v111, %v113) : (i64, i64) -> i64
    %v115 = "arith.constant"() <{value = 40 : i64}> : () -> i64
    %v116 = "eco.int.mul"(%arg39, %v115) : (i64, i64) -> i64
    %v117 = "eco.int.add"(%v114, %v116) : (i64, i64) -> i64
    %v118 = "arith.constant"() <{value = 41 : i64}> : () -> i64
    %v119 = "eco.int.mul"(%arg40, %v118) : (i64, i64) -> i64
    %v120 = "eco.int.add"(%v117, %v119) : (i64, i64) -> i64
    %v121 = "arith.constant"() <{value = 42 : i64}> : () -> i64
    %v122 = "eco.int.mul"(%arg41, %v121) : (i64, i64) -> i64
    %v123 = "eco.int.add"(%v120, %v122) : (i64, i64) -> i64
    %v124 = "arith.constant"() <{value = 43 : i64}> : () -> i64
    %v125 = "eco.int.mul"(%arg42, %v124) : (i64, i64) -> i64
    %v126 = "eco.int.add"(%v123, %v125) : (i64, i64) -> i64
    %v127 = "arith.constant"() <{value = 44 : i64}> : () -> i64
    %v128 = "eco.int.mul"(%arg43, %v127) : (i64, i64) -> i64
    %v129 = "eco.int.add"(%v126, %v128) : (i64, i64) -> i64
    %v130 = "arith.constant"() <{value = 45 : i64}> : () -> i64
    %v131 = "eco.int.mul"(%arg44, %v130) : (i64, i64) -> i64
    %v132 = "eco.int.add"(%v129, %v131) : (i64, i64) -> i64
    %v133 = "arith.constant"() <{value = 46 : i64}> : () -> i64
    %v134 = "eco.int.mul"(%arg45, %v133) : (i64, i64) -> i64
    %v135 = "eco.int.add"(%v132, %v134) : (i64, i64) -> i64
    %v136 = "arith.constant"() <{value = 47 : i64}> : () -> i64
    %v137 = "eco.int.mul"(%arg46, %v136) : (i64, i64) -> i64
    %v138 = "eco.int.add"(%v135, %v137) : (i64, i64) -> i64
    %v139 = "arith.constant"() <{value = 48 : i64}> : () -> i64
    %v140 = "eco.int.mul"(%arg47, %v139) : (i64, i64) -> i64
    %v141 = "eco.int.add"(%v138, %v140) : (i64, i64) -> i64
    %v142 = "arith.constant"() <{value = 49 : i64}> : () -> i64
    %v143 = "eco.int.mul"(%arg48, %v142) : (i64, i64) -> i64
    %v144 = "eco.int.add"(%v141, %v143) : (i64, i64) -> i64
    %v145 = "arith.constant"() <{value = 50 : i64}> : () -> i64
    %v146 = "eco.int.mul"(%arg49, %v145) : (i64, i64) -> i64
    %v147 = "eco.int.add"(%v144, %v146) : (i64, i64) -> i64
    %v148 = "arith.constant"() <{value = 51 : i64}> : () -> i64
    %v149 = "eco.int.mul"(%arg50, %v148) : (i64, i64) -> i64
    %v150 = "eco.int.add"(%v147, %v149) : (i64, i64) -> i64
    %v151 = "arith.constant"() <{value = 52 : i64}> : () -> i64
    %v152 = "eco.int.mul"(%arg51, %v151) : (i64, i64) -> i64
    %v153 = "eco.int.add"(%v150, %v152) : (i64, i64) -> i64
    %v154 = "arith.constant"() <{value = 53 : i64}> : () -> i64
    %v155 = "eco.int.mul"(%arg52, %v154) : (i64, i64) -> i64
    %v156 = "eco.int.add"(%v153, %v155) : (i64, i64) -> i64
    %v157 = "arith.constant"() <{value = 54 : i64}> : () -> i64
    %v158 = "eco.int.mul"(%arg53, %v157) : (i64, i64) -> i64
    %v159 = "eco.int.add"(%v156, %v158) : (i64, i64) -> i64
    %v160 = "arith.constant"() <{value = 55 : i64}> : () -> i64
    %v161 = "eco.int.mul"(%arg54, %v160) : (i64, i64) -> i64
    %v162 = "eco.int.add"(%v159, %v161) : (i64, i64) -> i64
    %v163 = "arith.constant"() <{value = 56 : i64}> : () -> i64
    %v164 = "eco.int.mul"(%arg55, %v163) : (i64, i64) -> i64
    %v165 = "eco.int.add"(%v162, %v164) : (i64, i64) -> i64
    %v166 = "arith.constant"() <{value = 57 : i64}> : () -> i64
    %v167 = "eco.int.mul"(%arg56, %v166) : (i64, i64) -> i64
    %v168 = "eco.int.add"(%v165, %v167) : (i64, i64) -> i64
    %v169 = "arith.constant"() <{value = 58 : i64}> : () -> i64
    %v170 = "eco.int.mul"(%arg57, %v169) : (i64, i64) -> i64
    %v171 = "eco.int.add"(%v168, %v170) : (i64, i64) -> i64
    %v172 = "arith.constant"() <{value = 59 : i64}> : () -> i64
    %v173 = "eco.int.mul"(%arg58, %v172) : (i64, i64) -> i64
    %v174 = "eco.int.add"(%v171, %v173) : (i64, i64) -> i64
    %v175 = "arith.constant"() <{value = 60 : i64}> : () -> i64
    %v176 = "eco.int.mul"(%arg59, %v175) : (i64, i64) -> i64
    %v177 = "eco.int.add"(%v174, %v176) : (i64, i64) -> i64
    %v178 = "arith.constant"() <{value = 61 : i64}> : () -> i64
    %v179 = "eco.int.mul"(%arg60, %v178) : (i64, i64) -> i64
    %v180 = "eco.int.add"(%v177, %v179) : (i64, i64) -> i64
    %v181 = "arith.constant"() <{value = 62 : i64}> : () -> i64
    %v182 = "eco.int.mul"(%arg61, %v181) : (i64, i64) -> i64
    %v183 = "eco.int.add"(%v180, %v182) : (i64, i64) -> i64
    %v184 = "arith.constant"() <{value = 63 : i64}> : () -> i64
    %v185 = "eco.int.mul"(%arg62, %v184) : (i64, i64) -> i64
    %v186 = "eco.int.add"(%v183, %v185) : (i64, i64) -> i64
    %v187 = "arith.constant"() <{value = 64 : i64}> : () -> i64
    %v188 = "eco.int.mul"(%arg63, %v187) : (i64, i64) -> i64
    %v189 = "eco.int.add"(%v186, %v188) : (i64, i64) -> i64
    %v190 = "arith.constant"() <{value = 65 : i64}> : () -> i64
    %v191 = "eco.int.mul"(%arg64, %v190) : (i64, i64) -> i64
    %v192 = "eco.int.add"(%v189, %v191) : (i64, i64) -> i64
    %v193 = "arith.constant"() <{value = 66 : i64}> : () -> i64
    %v194 = "eco.int.mul"(%arg65, %v193) : (i64, i64) -> i64
    %v195 = "eco.int.add"(%v192, %v194) : (i64, i64) -> i64
    %v196 = "arith.constant"() <{value = 67 : i64}> : () -> i64
    %v197 = "eco.int.mul"(%arg66, %v196) : (i64, i64) -> i64
    %v198 = "eco.int.add"(%v195, %v197) : (i64, i64) -> i64
    %v199 = "arith.constant"() <{value = 68 : i64}> : () -> i64
    %v200 = "eco.int.mul"(%arg67, %v199) : (i64, i64) -> i64
    %v201 = "eco.int.add"(%v198, %v200) : (i64, i64) -> i64
    %v202 = "arith.constant"() <{value = 69 : i64}> : () -> i64
    %v203 = "eco.int.mul"(%arg68, %v202) : (i64, i64) -> i64
    %v204 = "eco.int.add"(%v201, %v203) : (i64, i64) -> i64
    %v205 = "arith.constant"() <{value = 70 : i64}> : () -> i64
    %v206 = "eco.int.mul"(%arg69, %v205) : (i64, i64) -> i64
    %v207 = "eco.int.add"(%v204, %v206) : (i64, i64) -> i64
    %v208 = "arith.constant"() <{value = 71 : i64}> : () -> i64
    %v209 = "eco.int.mul"(%arg70, %v208) : (i64, i64) -> i64
    %v210 = "eco.int.add"(%v207, %v209) : (i64, i64) -> i64
    %v211 = "arith.constant"() <{value = 72 : i64}> : () -> i64
    %v212 = "eco.int.mul"(%arg71, %v211) : (i64, i64) -> i64
    %v213 = "eco.int.add"(%v210, %v212) : (i64, i64) -> i64
    %v214 = "arith.constant"() <{value = 73 : i64}> : () -> i64
    %v215 = "eco.int.mul"(%arg72, %v214) : (i64, i64) -> i64
    %v216 = "eco.int.add"(%v213, %v215) : (i64, i64) -> i64
    %v217 = "arith.constant"() <{value = 74 : i64}> : () -> i64
    %v218 = "eco.int.mul"(%arg73, %v217) : (i64, i64) -> i64
    %v219 = "eco.int.add"(%v216, %v218) : (i64, i64) -> i64
    %v220 = "arith.constant"() <{value = 75 : i64}> : () -> i64
    %v221 = "eco.int.mul"(%arg74, %v220) : (i64, i64) -> i64
    %v222 = "eco.int.add"(%v219, %v221) : (i64, i64) -> i64
    %v223 = "arith.constant"() <{value = 76 : i64}> : () -> i64
    %v224 = "eco.int.mul"(%arg75, %v223) : (i64, i64) -> i64
    %v225 = "eco.int.add"(%v222, %v224) : (i64, i64) -> i64
    %v226 = "arith.constant"() <{value = 77 : i64}> : () -> i64
    %v227 = "eco.int.mul"(%arg76, %v226) : (i64, i64) -> i64
    %v228 = "eco.int.add"(%v225, %v227) : (i64, i64) -> i64
    %v229 = "arith.constant"() <{value = 78 : i64}> : () -> i64
    %v230 = "eco.int.mul"(%arg77, %v229) : (i64, i64) -> i64
    %v231 = "eco.int.add"(%v228, %v230) : (i64, i64) -> i64
    %v232 = "arith.constant"() <{value = 79 : i64}> : () -> i64
    %v233 = "eco.int.mul"(%arg78, %v232) : (i64, i64) -> i64
    %v234 = "eco.int.add"(%v231, %v233) : (i64, i64) -> i64
    %v235 = "arith.constant"() <{value = 80 : i64}> : () -> i64
    %v236 = "eco.int.mul"(%arg79, %v235) : (i64, i64) -> i64
    %v237 = "eco.int.add"(%v234, %v236) : (i64, i64) -> i64
    %v238 = "arith.constant"() <{value = 81 : i64}> : () -> i64
    %v239 = "eco.int.mul"(%arg80, %v238) : (i64, i64) -> i64
    %v240 = "eco.int.add"(%v237, %v239) : (i64, i64) -> i64
    %v241 = "arith.constant"() <{value = 82 : i64}> : () -> i64
    %v242 = "eco.int.mul"(%arg81, %v241) : (i64, i64) -> i64
    %v243 = "eco.int.add"(%v240, %v242) : (i64, i64) -> i64
    %v244 = "arith.constant"() <{value = 83 : i64}> : () -> i64
    %v245 = "eco.int.mul"(%arg82, %v244) : (i64, i64) -> i64
    %v246 = "eco.int.add"(%v243, %v245) : (i64, i64) -> i64
    %v247 = "arith.constant"() <{value = 84 : i64}> : () -> i64
    %v248 = "eco.int.mul"(%arg83, %v247) : (i64, i64) -> i64
    %v249 = "eco.int.add"(%v246, %v248) : (i64, i64) -> i64
    %v250 = "arith.constant"() <{value = 85 : i64}> : () -> i64
    %v251 = "eco.int.mul"(%arg84, %v250) : (i64, i64) -> i64
    %v252 = "eco.int.add"(%v249, %v251) : (i64, i64) -> i64
    %v253 = "arith.constant"() <{value = 86 : i64}> : () -> i64
    %v254 = "eco.int.mul"(%arg85, %v253) : (i64, i64) -> i64
    %v255 = "eco.int.add"(%v252, %v254) : (i64, i64) -> i64
    %v256 = "arith.constant"() <{value = 87 : i64}> : () -> i64
    %v257 = "eco.int.mul"(%arg86, %v256) : (i64, i64) -> i64
    %v258 = "eco.int.add"(%v255, %v257) : (i64, i64) -> i64
    %v259 = "arith.constant"() <{value = 88 : i64}> : () -> i64
    %v260 = "eco.int.mul"(%arg87, %v259) : (i64, i64) -> i64
    %v261 = "eco.int.add"(%v258, %v260) : (i64, i64) -> i64
    %v262 = "arith.constant"() <{value = 89 : i64}> : () -> i64
    %v263 = "eco.int.mul"(%arg88, %v262) : (i64, i64) -> i64
    %v264 = "eco.int.add"(%v261, %v263) : (i64, i64) -> i64
    %v265 = "arith.constant"() <{value = 90 : i64}> : () -> i64
    %v266 = "eco.int.mul"(%arg89, %v265) : (i64, i64) -> i64
    %v267 = "eco.int.add"(%v264, %v266) : (i64, i64) -> i64
    %v268 = "arith.constant"() <{value = 91 : i64}> : () -> i64
    %v269 = "eco.int.mul"(%arg90, %v268) : (i64, i64) -> i64
    %v270 = "eco.int.add"(%v267, %v269) : (i64, i64) -> i64
    %v271 = "arith.constant"() <{value = 92 : i64}> : () -> i64
    %v272 = "eco.int.mul"(%arg91, %v271) : (i64, i64) -> i64
    %v273 = "eco.int.add"(%v270, %v272) : (i64, i64) -> i64
    %v274 = "arith.constant"() <{value = 93 : i64}> : () -> i64
    %v275 = "eco.int.mul"(%arg92, %v274) : (i64, i64) -> i64
    %v276 = "eco.int.add"(%v273, %v275) : (i64, i64) -> i64
    %v277 = "arith.constant"() <{value = 94 : i64}> : () -> i64
    %v278 = "eco.int.mul"(%arg93, %v277) : (i64, i64) -> i64
    %v279 = "eco.int.add"(%v276, %v278) : (i64, i64) -> i64
    %v280 = "arith.constant"() <{value = 95 : i64}> : () -> i64
    %v281 = "eco.int.mul"(%arg94, %v280) : (i64, i64) -> i64
    %v282 = "eco.int.add"(%v279, %v281) : (i64, i64) -> i64
    %v283 = "arith.constant"() <{value = 96 : i64}> : () -> i64
    %v284 = "eco.int.mul"(%arg95, %v283) : (i64, i64) -> i64
    %v285 = "eco.int.add"(%v282, %v284) : (i64, i64) -> i64
    %v286 = "arith.constant"() <{value = 97 : i64}> : () -> i64
    %v287 = "eco.int.mul"(%arg96, %v286) : (i64, i64) -> i64
    %v288 = "eco.int.add"(%v285, %v287) : (i64, i64) -> i64
    %v289 = "arith.constant"() <{value = 98 : i64}> : () -> i64
    %v290 = "eco.int.mul"(%arg97, %v289) : (i64, i64) -> i64
    %v291 = "eco.int.add"(%v288, %v290) : (i64, i64) -> i64
    %v292 = "arith.constant"() <{value = 99 : i64}> : () -> i64
    %v293 = "eco.int.mul"(%arg98, %v292) : (i64, i64) -> i64
    %v294 = "eco.int.add"(%v291, %v293) : (i64, i64) -> i64
    %v295 = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %v296 = "eco.int.mul"(%arg99, %v295) : (i64, i64) -> i64
    %v297 = "eco.int.add"(%v294, %v296) : (i64, i64) -> i64
    %v298 = "arith.constant"() <{value = 101 : i64}> : () -> i64
    %v299 = "eco.int.mul"(%arg100, %v298) : (i64, i64) -> i64
    %v300 = "eco.int.add"(%v297, %v299) : (i64, i64) -> i64
    %v301 = "arith.constant"() <{value = 102 : i64}> : () -> i64
    %v302 = "eco.int.mul"(%arg101, %v301) : (i64, i64) -> i64
    %v303 = "eco.int.add"(%v300, %v302) : (i64, i64) -> i64
    %v304 = "arith.constant"() <{value = 103 : i64}> : () -> i64
    %v305 = "eco.int.mul"(%arg102, %v304) : (i64, i64) -> i64
    %v306 = "eco.int.add"(%v303, %v305) : (i64, i64) -> i64
    %v307 = "arith.constant"() <{value = 104 : i64}> : () -> i64
    %v308 = "eco.int.mul"(%arg103, %v307) : (i64, i64) -> i64
    %v309 = "eco.int.add"(%v306, %v308) : (i64, i64) -> i64
    %v310 = "arith.constant"() <{value = 105 : i64}> : () -> i64
    %v311 = "eco.int.mul"(%arg104, %v310) : (i64, i64) -> i64
    %v312 = "eco.int.add"(%v309, %v311) : (i64, i64) -> i64
    %v313 = "arith.constant"() <{value = 106 : i64}> : () -> i64
    %v314 = "eco.int.mul"(%arg105, %v313) : (i64, i64) -> i64
    %v315 = "eco.int.add"(%v312, %v314) : (i64, i64) -> i64
    %v316 = "arith.constant"() <{value = 107 : i64}> : () -> i64
    %v317 = "eco.int.mul"(%arg106, %v316) : (i64, i64) -> i64
    %v318 = "eco.int.add"(%v315, %v317) : (i64, i64) -> i64
    %v319 = "arith.constant"() <{value = 108 : i64}> : () -> i64
    %v320 = "eco.int.mul"(%arg107, %v319) : (i64, i64) -> i64
    %v321 = "eco.int.add"(%v318, %v320) : (i64, i64) -> i64
    %v322 = "arith.constant"() <{value = 109 : i64}> : () -> i64
    %v323 = "eco.int.mul"(%arg108, %v322) : (i64, i64) -> i64
    %v324 = "eco.int.add"(%v321, %v323) : (i64, i64) -> i64
    %v325 = "arith.constant"() <{value = 110 : i64}> : () -> i64
    %v326 = "eco.int.mul"(%arg109, %v325) : (i64, i64) -> i64
    %v327 = "eco.int.add"(%v324, %v326) : (i64, i64) -> i64
    %v328 = "arith.constant"() <{value = 111 : i64}> : () -> i64
    %v329 = "eco.int.mul"(%arg110, %v328) : (i64, i64) -> i64
    %v330 = "eco.int.add"(%v327, %v329) : (i64, i64) -> i64
    %v331 = "arith.constant"() <{value = 112 : i64}> : () -> i64
    %v332 = "eco.int.mul"(%arg111, %v331) : (i64, i64) -> i64
    %v333 = "eco.int.add"(%v330, %v332) : (i64, i64) -> i64
    %v334 = "arith.constant"() <{value = 113 : i64}> : () -> i64
    %v335 = "eco.int.mul"(%arg112, %v334) : (i64, i64) -> i64
    %v336 = "eco.int.add"(%v333, %v335) : (i64, i64) -> i64
    %v337 = "arith.constant"() <{value = 114 : i64}> : () -> i64
    %v338 = "eco.int.mul"(%arg113, %v337) : (i64, i64) -> i64
    %v339 = "eco.int.add"(%v336, %v338) : (i64, i64) -> i64
    %v340 = "arith.constant"() <{value = 115 : i64}> : () -> i64
    %v341 = "eco.int.mul"(%arg114, %v340) : (i64, i64) -> i64
    %v342 = "eco.int.add"(%v339, %v341) : (i64, i64) -> i64
    %v343 = "arith.constant"() <{value = 116 : i64}> : () -> i64
    %v344 = "eco.int.mul"(%arg115, %v343) : (i64, i64) -> i64
    %v345 = "eco.int.add"(%v342, %v344) : (i64, i64) -> i64
    %v346 = "arith.constant"() <{value = 117 : i64}> : () -> i64
    %v347 = "eco.int.mul"(%arg116, %v346) : (i64, i64) -> i64
    %v348 = "eco.int.add"(%v345, %v347) : (i64, i64) -> i64
    %v349 = "arith.constant"() <{value = 118 : i64}> : () -> i64
    %v350 = "eco.int.mul"(%arg117, %v349) : (i64, i64) -> i64
    %v351 = "eco.int.add"(%v348, %v350) : (i64, i64) -> i64
    %v352 = "arith.constant"() <{value = 119 : i64}> : () -> i64
    %v353 = "eco.int.mul"(%arg118, %v352) : (i64, i64) -> i64
    %v354 = "eco.int.add"(%v351, %v353) : (i64, i64) -> i64
    %v355 = "arith.constant"() <{value = 120 : i64}> : () -> i64
    %v356 = "eco.int.mul"(%arg119, %v355) : (i64, i64) -> i64
    %v357 = "eco.int.add"(%v354, %v356) : (i64, i64) -> i64
    %v358 = "arith.constant"() <{value = 121 : i64}> : () -> i64
    %v359 = "eco.int.mul"(%arg120, %v358) : (i64, i64) -> i64
    %v360 = "eco.int.add"(%v357, %v359) : (i64, i64) -> i64
    %v361 = "arith.constant"() <{value = 122 : i64}> : () -> i64
    %v362 = "eco.int.mul"(%arg121, %v361) : (i64, i64) -> i64
    %v363 = "eco.int.add"(%v360, %v362) : (i64, i64) -> i64
    %v364 = "arith.constant"() <{value = 123 : i64}> : () -> i64
    %v365 = "eco.int.mul"(%arg122, %v364) : (i64, i64) -> i64
    %v366 = "eco.int.add"(%v363, %v365) : (i64, i64) -> i64
    %v367 = "arith.constant"() <{value = 124 : i64}> : () -> i64
    %v368 = "eco.int.mul"(%arg123, %v367) : (i64, i64) -> i64
    %v369 = "eco.int.add"(%v366, %v368) : (i64, i64) -> i64
    %v370 = "arith.constant"() <{value = 125 : i64}> : () -> i64
    %v371 = "eco.int.mul"(%arg124, %v370) : (i64, i64) -> i64
    %v372 = "eco.int.add"(%v369, %v371) : (i64, i64) -> i64
    %v373 = "arith.constant"() <{value = 126 : i64}> : () -> i64
    %v374 = "eco.int.mul"(%arg125, %v373) : (i64, i64) -> i64
    %v375 = "eco.int.add"(%v372, %v374) : (i64, i64) -> i64
    %v376 = "arith.constant"() <{value = 127 : i64}> : () -> i64
    %v377 = "eco.int.mul"(%arg126, %v376) : (i64, i64) -> i64
    %v378 = "eco.int.add"(%v375, %v377) : (i64, i64) -> i64
    %v379 = "arith.constant"() <{value = 128 : i64}> : () -> i64
    %v380 = "eco.int.mul"(%arg127, %v379) : (i64, i64) -> i64
    %v381 = "eco.int.add"(%v378, %v380) : (i64, i64) -> i64
    %v382 = "arith.constant"() <{value = 129 : i64}> : () -> i64
    %v383 = "eco.int.mul"(%arg128, %v382) : (i64, i64) -> i64
    %v384 = "eco.int.add"(%v381, %v383) : (i64, i64) -> i64
    %v385 = "arith.constant"() <{value = 130 : i64}> : () -> i64
    %v386 = "eco.int.mul"(%arg129, %v385) : (i64, i64) -> i64
    %v387 = "eco.int.add"(%v384, %v386) : (i64, i64) -> i64
    "eco.return"(%v387) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "wide_main", sym_visibility = "private"}> ({
    %v1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %v2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %v3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %v4 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %v5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %v6 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %v7 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %v8 = "arith.constant"() <{value = 8 : i64}> : () -> i64
    %v9 = "arith.constant"() <{value = 9 : i64}> : () -> i64
    %v10 = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %v11 = "arith.constant"() <{value = 11 : i64}> : () -> i64
    %v12 = "arith.constant"() <{value = 12 : i64}> : () -> i64
    %v13 = "arith.constant"() <{value = 13 : i64}> : () -> i64
    %v14 = "arith.constant"() <{value = 14 : i64}> : () -> i64
    %v15 = "arith.constant"() <{value = 15 : i64}> : () -> i64
    %v16 = "arith.constant"() <{value = 16 : i64}> : () -> i64
    %v17 = "arith.constant"() <{value = 17 : i64}> : () -> i64
    %v18 = "arith.constant"() <{value = 18 : i64}> : () -> i64
    %v19 = "arith.constant"() <{value = 19 : i64}> : () -> i64
    %v20 = "arith.constant"() <{value = 20 : i64}> : () -> i64
    %v21 = "arith.constant"() <{value = 21 : i64}> : () -> i64
    %v22 = "arith.constant"() <{value = 22 : i64}> : () -> i64
    %v23 = "arith.constant"() <{value = 23 : i64}> : () -> i64
    %v24 = "arith.constant"() <{value = 24 : i64}> : () -> i64
    %v25 = "arith.constant"() <{value = 25 : i64}> : () -> i64
    %v26 = "arith.constant"() <{value = 26 : i64}> : () -> i64
    %v27 = "arith.constant"() <{value = 27 : i64}> : () -> i64
    %v28 = "arith.constant"() <{value = 28 : i64}> : () -> i64
    %v29 = "arith.constant"() <{value = 29 : i64}> : () -> i64
    %v30 = "arith.constant"() <{value = 30 : i64}> : () -> i64
    %v31 = "arith.constant"() <{value = 31 : i64}> : () -> i64
    %v32 = "arith.constant"() <{value = 32 : i64}> : () -> i64
    %v33 = "arith.constant"() <{value = 33 : i64}> : () -> i64
    %v34 = "arith.constant"() <{value = 34 : i64}> : () -> i64
    %v35 = "arith.constant"() <{value = 35 : i64}> : () -> i64
    %v36 = "arith.constant"() <{value = 36 : i64}> : () -> i64
    %v37 = "arith.constant"() <{value = 37 : i64}> : () -> i64
    %v38 = "arith.constant"() <{value = 38 : i64}> : () -> i64
    %v39 = "arith.constant"() <{value = 39 : i64}> : () -> i64
    %v40 = "arith.constant"() <{value = 40 : i64}> : () -> i64
    %v41 = "arith.constant"() <{value = 41 : i64}> : () -> i64
    %v42 = "arith.constant"() <{value = 42 : i64}> : () -> i64
    %v43 = "arith.constant"() <{value = 43 : i64}> : () -> i64
    %v44 = "arith.constant"() <{value = 44 : i64}> : () -> i64
    %v45 = "arith.constant"() <{value = 45 : i64}> : () -> i64
    %v46 = "arith.constant"() <{value = 46 : i64}> : () -> i64
    %v47 = "arith.constant"() <{value = 47 : i64}> : () -> i64
    %v48 = "arith.constant"() <{value = 48 : i64}> : () -> i64
    %v49 = "arith.constant"() <{value = 49 : i64}> : () -> i64
    %v50 = "arith.constant"() <{value = 50 : i64}> : () -> i64
    %v51 = "arith.constant"() <{value = 51 : i64}> : () -> i64
    %v52 = "arith.constant"() <{value = 52 : i64}> : () -> i64
    %v53 = "arith.constant"() <{value = 53 : i64}> : () -> i64
    %v54 = "arith.constant"() <{value = 54 : i64}> : () -> i64
    %v55 = "arith.constant"() <{value = 55 : i64}> : () -> i64
    %v56 = "arith.constant"() <{value = 56 : i64}> : () -> i64
    %v57 = "arith.constant"() <{value = 57 : i64}> : () -> i64
    %v58 = "arith.constant"() <{value = 58 : i64}> : () -> i64
    %v59 = "arith.constant"() <{value = 59 : i64}> : () -> i64
    %v60 = "arith.constant"() <{value = 60 : i64}> : () -> i64
    %v61 = "arith.constant"() <{value = 61 : i64}> : () -> i64
    %v62 = "arith.constant"() <{value = 62 : i64}> : () -> i64
    %v63 = "arith.constant"() <{value = 63 : i64}> : () -> i64
    %v64 = "arith.constant"() <{value = 64 : i64}> : () -> i64
    %v65 = "arith.constant"() <{value = 65 : i64}> : () -> i64
    %v66 = "arith.constant"() <{value = 66 : i64}> : () -> i64
    %v67 = "arith.constant"() <{value = 67 : i64}> : () -> i64
    %v68 = "arith.constant"() <{value = 68 : i64}> : () -> i64
    %v69 = "arith.constant"() <{value = 69 : i64}> : () -> i64
    %v70 = "arith.constant"() <{value = 70 : i64}> : () -> i64
    %v71 = "arith.constant"() <{value = 71 : i64}> : () -> i64
    %v72 = "arith.constant"() <{value = 72 : i64}> : () -> i64
    %v73 = "arith.constant"() <{value = 73 : i64}> : () -> i64
    %v74 = "arith.constant"() <{value = 74 : i64}> : () -> i64
    %v75 = "arith.constant"() <{value = 75 : i64}> : () -> i64
    %v76 = "arith.constant"() <{value = 76 : i64}> : () -> i64
    %v77 = "arith.constant"() <{value = 77 : i64}> : () -> i64
    %v78 = "arith.constant"() <{value = 78 : i64}> : () -> i64
    %v79 = "arith.constant"() <{value = 79 : i64}> : () -> i64
    %v80 = "arith.constant"() <{value = 80 : i64}> : () -> i64
    %v81 = "arith.constant"() <{value = 81 : i64}> : () -> i64
    %v82 = "arith.constant"() <{value = 82 : i64}> : () -> i64
    %v83 = "arith.constant"() <{value = 83 : i64}> : () -> i64
    %v84 = "arith.constant"() <{value = 84 : i64}> : () -> i64
    %v85 = "arith.constant"() <{value = 85 : i64}> : () -> i64
    %v86 = "arith.constant"() <{value = 86 : i64}> : () -> i64
    %v87 = "arith.constant"() <{value = 87 : i64}> : () -> i64
    %v88 = "arith.constant"() <{value = 88 : i64}> : () -> i64
    %v89 = "arith.constant"() <{value = 89 : i64}> : () -> i64
    %v90 = "arith.constant"() <{value = 90 : i64}> : () -> i64
    %v91 = "arith.constant"() <{value = 91 : i64}> : () -> i64
    %v92 = "arith.constant"() <{value = 92 : i64}> : () -> i64
    %v93 = "arith.constant"() <{value = 93 : i64}> : () -> i64
    %v94 = "arith.constant"() <{value = 94 : i64}> : () -> i64
    %v95 = "arith.constant"() <{value = 95 : i64}> : () -> i64
    %v96 = "arith.constant"() <{value = 96 : i64}> : () -> i64
    %v97 = "arith.constant"() <{value = 97 : i64}> : () -> i64
    %v98 = "arith.constant"() <{value = 98 : i64}> : () -> i64
    %v99 = "arith.constant"() <{value = 99 : i64}> : () -> i64
    %v100 = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %v101 = "arith.constant"() <{value = 101 : i64}> : () -> i64
    %v102 = "arith.constant"() <{value = 102 : i64}> : () -> i64
    %v103 = "arith.constant"() <{value = 103 : i64}> : () -> i64
    %v104 = "arith.constant"() <{value = 104 : i64}> : () -> i64
    %v105 = "arith.constant"() <{value = 105 : i64}> : () -> i64
    %v106 = "arith.constant"() <{value = 106 : i64}> : () -> i64
    %v107 = "arith.constant"() <{value = 107 : i64}> : () -> i64
    %v108 = "arith.constant"() <{value = 108 : i64}> : () -> i64
    %v109 = "arith.constant"() <{value = 109 : i64}> : () -> i64
    %v110 = "arith.constant"() <{value = 110 : i64}> : () -> i64
    %v111 = "arith.constant"() <{value = 111 : i64}> : () -> i64
    %v112 = "arith.constant"() <{value = 112 : i64}> : () -> i64
    %v113 = "arith.constant"() <{value = 113 : i64}> : () -> i64
    %v114 = "arith.constant"() <{value = 114 : i64}> : () -> i64
    %v115 = "arith.constant"() <{value = 115 : i64}> : () -> i64
    %v116 = "arith.constant"() <{value = 116 : i64}> : () -> i64
    %v117 = "arith.constant"() <{value = 117 : i64}> : () -> i64
    %v118 = "arith.constant"() <{value = 118 : i64}> : () -> i64
    %v119 = "arith.constant"() <{value = 119 : i64}> : () -> i64
    %v120 = "arith.constant"() <{value = 120 : i64}> : () -> i64
    %v121 = "arith.constant"() <{value = 121 : i64}> : () -> i64
    %v122 = "arith.constant"() <{value = 122 : i64}> : () -> i64
    %v123 = "arith.constant"() <{value = 123 : i64}> : () -> i64
    %v124 = "arith.constant"() <{value = 124 : i64}> : () -> i64
    %v125 = "arith.constant"() <{value = 125 : i64}> : () -> i64
    %v126 = "arith.constant"() <{value = 126 : i64}> : () -> i64
    %v127 = "arith.constant"() <{value = 127 : i64}> : () -> i64
    %v128 = "arith.constant"() <{value = 128 : i64}> : () -> i64
    %v129 = "arith.constant"() <{value = 129 : i64}> : () -> i64
    %v130 = "arith.constant"() <{value = 130 : i64}> : () -> i64
    %v131 = "eco.call"(%v1, %v2, %v3, %v4, %v5, %v6, %v7, %v8, %v9, %v10, %v11, %v12, %v13, %v14, %v15, %v16, %v17, %v18, %v19, %v20, %v21, %v22, %v23, %v24, %v25, %v26, %v27, %v28, %v29, %v30, %v31, %v32, %v33, %v34, %v35, %v36, %v37, %v38, %v39, %v40, %v41, %v42, %v43, %v44, %v45, %v46, %v47, %v48, %v49, %v50, %v51, %v52, %v53, %v54, %v55, %v56, %v57, %v58, %v59, %v60, %v61, %v62, %v63, %v64, %v65, %v66, %v67, %v68, %v69, %v70, %v71, %v72, %v73, %v74, %v75, %v76, %v77, %v78, %v79, %v80, %v81, %v82, %v83, %v84, %v85, %v86, %v87, %v88, %v89, %v90, %v91, %v92, %v93, %v94, %v95, %v96, %v97, %v98, %v99, %v100, %v101, %v102, %v103, %v104, %v105, %v106, %v107, %v108, %v109, %v110, %v111, %v112, %v113, %v114, %v115, %v116, %v117, %v118, %v119, %v120, %v121, %v122, %v123, %v124, %v125, %v126, %v127, %v128, %v129, %v130) {callee = @wide} : (i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64) -> i64
    %v132 = "eco.string_literal"() {value = "direct"} : () -> !eco.value
    "eco.dbg"(%v132, %v131) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v133 = "eco.papCreate"() {arity = 130 : i64, function = @wide, num_captured = 0 : i64} : () -> !eco.value
    %v134 = "eco.papExtend"(%v133, %v1, %v2, %v3, %v4, %v5, %v6, %v7, %v8, %v9, %v10, %v11, %v12, %v13, %v14, %v15, %v16, %v17, %v18, %v19, %v20, %v21, %v22, %v23, %v24, %v25, %v26, %v27, %v28, %v29, %v30, %v31, %v32, %v33, %v34, %v35, %v36, %v37, %v38, %v39, %v40, %v41, %v42, %v43, %v44, %v45, %v46, %v47, %v48, %v49, %v50, %v51, %v52, %v53, %v54, %v55, %v56, %v57, %v58, %v59, %v60, %v61, %v62, %v63, %v64, %v65, %v66, %v67, %v68, %v69, %v70, %v71, %v72, %v73, %v74, %v75, %v76, %v77, %v78, %v79, %v80, %v81, %v82, %v83, %v84, %v85, %v86, %v87, %v88, %v89, %v90, %v91, %v92, %v93, %v94, %v95, %v96, %v97, %v98, %v99, %v100, %v101, %v102, %v103, %v104, %v105, %v106, %v107, %v108, %v109, %v110, %v111, %v112, %v113, %v114, %v115, %v116, %v117, %v118, %v119, %v120, %v121, %v122, %v123, %v124, %v125, %v126, %v127, %v128, %v129, %v130) {remaining_arity = 130 : i64, slot_kinds = array<i8: 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1>} : (!eco.value, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64) -> i64
    %v135 = "eco.string_literal"() {value = "closure"} : () -> !eco.value
    "eco.dbg"(%v135, %v134) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v136 = "eco.papExtend"(%v133, %v1, %v2, %v3, %v4, %v5, %v6, %v7, %v8, %v9, %v10, %v11, %v12, %v13, %v14, %v15, %v16, %v17, %v18, %v19, %v20, %v21, %v22, %v23, %v24, %v25, %v26, %v27, %v28, %v29, %v30, %v31, %v32, %v33, %v34, %v35, %v36, %v37, %v38, %v39, %v40, %v41, %v42, %v43, %v44, %v45, %v46, %v47, %v48, %v49, %v50, %v51, %v52, %v53, %v54, %v55, %v56, %v57, %v58, %v59, %v60, %v61, %v62, %v63, %v64, %v65, %v66, %v67, %v68, %v69, %v70, %v71, %v72, %v73, %v74, %v75, %v76, %v77, %v78, %v79, %v80, %v81, %v82, %v83, %v84, %v85, %v86, %v87, %v88, %v89, %v90, %v91, %v92, %v93, %v94, %v95, %v96, %v97, %v98, %v99, %v100, %v101, %v102, %v103, %v104, %v105, %v106, %v107, %v108, %v109, %v110, %v111, %v112, %v113, %v114, %v115, %v116, %v117, %v118, %v119, %v120, %v121, %v122, %v123, %v124, %v125, %v126, %v127, %v128, %v129) {remaining_arity = 130 : i64, slot_kinds = array<i8: 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1>} : (!eco.value, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64) -> !eco.value
    %v137 = "eco.papExtend"(%v136, %v130) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    %v138 = "eco.string_literal"() {value = "partial"} : () -> !eco.value
    "eco.dbg"(%v138, %v137) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %v139 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%v139) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.call"() {callee = @wide_main} : () -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
