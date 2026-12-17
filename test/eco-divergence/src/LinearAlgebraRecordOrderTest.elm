module LinearAlgebraRecordOrderTest exposing (main)

{-| `Debug.toString` of the records `Math.Vector4.toRecord` and `Math.Matrix4.toRecord` return. Under
Elm they are JavaScript objects that MJS.js builds field by field, and `_Debug_toAnsiString` prints an
object's fields in insertion order: `x, y, z, w` for a Vec4 and `m11, m21, m31, m41, m12, ...` (column
by column) for a Mat4. eco builds every record in its layout order, fields sorted by name
(`computeRecordLayout`; elm-explorations-kernel/src/linear-algebra/MJSExports.cpp), and prints it in
that order: `w, x, y, z` and `m11, m12, m13, m14, m21, ...`. The field values are the same; only the
printed order differs. Records Elm code builds print sorted under both (the Vec2 and Vec3 records are
sorted in MJS.js too). The CHECK lines are eco's output; the `-- ELM:` lines are stock Elm 0.19.1's,
recorded on node.
-}

-- DIVERGENCE: Elm prints a kernel-built record's fields in the JavaScript object's insertion order (x, y, z, w; m11, m21, m31, ...); eco prints every record's fields sorted by name (design_docs/elm-divergence.md 4.10)
-- CHECK: vec4 record: { w = 4, x = 1, y = 2, z = 3 }
-- CHECK: mat4 record: { m11 = 11, m12 = 12, m13 = 13, m14 = 14, m21 = 21, m22 = 22, m23 = 23, m24 = 24, m31 = 31, m32 = 32, m33 = 33, m34 = 34, m41 = 41, m42 = 42, m43 = 43, m44 = 44 }
-- CHECK: vec3 record: { x = 1, y = 2, z = 3 }
-- CHECK: elm-built record: { w = 4, x = 1, y = 2, z = 3 }
-- ELM: vec4 record: { x = 1, y = 2, z = 3, w = 4 }
-- ELM: mat4 record: { m11 = 11, m21 = 21, m31 = 31, m41 = 41, m12 = 12, m22 = 22, m32 = 32, m42 = 42, m13 = 13, m23 = 23, m33 = 33, m43 = 43, m14 = 14, m24 = 24, m34 = 34, m44 = 44 }
-- ELM: vec3 record: { x = 1, y = 2, z = 3 }
-- ELM: elm-built record: { w = 4, x = 1, y = 2, z = 3 }

import Math.Matrix4 as M4
import Math.Vector3 as V3
import Math.Vector4 as V4


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


report : ()
report =
    let
        _ = Debug.log "vec4 record" (V4.toRecord (V4.vec4 1 2 3 4))
        _ =
            Debug.log "mat4 record"
                (M4.toRecord
                    (M4.fromRecord
                        { m11 = 11, m12 = 12, m13 = 13, m14 = 14
                        , m21 = 21, m22 = 22, m23 = 23, m24 = 24
                        , m31 = 31, m32 = 32, m33 = 33, m34 = 34
                        , m41 = 41, m42 = 42, m43 = 43, m44 = 44
                        }
                    )
                )
        _ = Debug.log "vec3 record" (V3.toRecord (V3.vec3 1 2 3))
        _ = Debug.log "elm-built record" { x = 1, y = 2, z = 3, w = 4 }
    in
    ()
