from var import *
c=cases; b=dict(A=c.MA,B=c.HB,C=c.HC); H_=c.HC
def C(new): return dict(b,C=H_.replace('hollow =\n    Hollow',new))
vs=[('base',b),('identity <|',C('hollow =\n    identity <|\n        Hollow')),('identity ()',C('hollow =\n    identity Hollow')),('let',C('hollow =\n    let\n        x =\n            Hollow\n    in\n    x')),
('if',C('hollow =\n    if List.isEmpty [ 1 ] then\n        Hollow\n\n    else\n        Hollow')),
('annot Int',C('hollow =\n    identity <|\n        Hollow') and dict(b,C=H_.replace('hollow : Box a\nhollow =\n    Hollow','hollow : Box Int\nhollow =\n    identity <|\n        Hollow'))),
('Box String',dict(b,C=H_.replace('hollow : Box a\nhollow =\n    Hollow','hollow : Box String\nhollow =\n    identity <|\n        Hollow'))),
('other name for ctor',dict(b,C=H_.replace('hollow =\n    Hollow','hollow =\n    identity <|\n        Hollow').replace('Hollow','Zollow').replace('Box','Pox')))]
show(vs,'B_d')
