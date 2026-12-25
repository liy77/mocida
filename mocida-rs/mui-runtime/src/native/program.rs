//! Multi-document native applications. Resolve only data, never project-supplied executables.
use super::script::{Vm,Value};
use mui_syntax::{ast::*,loader};
use mikasa_syntax::expr::ExprKind;
use std::{path::{Path,PathBuf},io,collections::HashMap};

pub struct Program {
    pub entry:String,
    pub views:HashMap<String,View>,
    pub sources:Vec<PathBuf>,
    pub imports:usize,
    pub app:AppConfig,
}
pub fn prop<'a>(e:&'a Element,key:&str)->Option<&'a PropValue>{
    e.props.iter().find(|p|p.name==key).map(|p|&p.value)
}
pub fn name<'a>(e:&'a Element,key:&str)->Option<&'a str>{
    if let Some(PropValue::Expr(v))=prop(e,key) {
        if let ExprKind::Ident(id)=&v.kind{return Some(id)}
    }
    None
}
pub fn value(vm:&Vm,v:&PropValue)->Option<Value>{
    match v {
        PropValue::Expr(x)=>Some(vm.eval(x)),
        PropValue::Mui(MuiValue::Enum{member,ty})=>Some(ty.as_ref().and_then(|t|vm.values.get(&format!("{t}.{member}"))).cloned().unwrap_or_else(||Value::Str(member.clone()))),
        PropValue::Mui(MuiValue::Color{r,g,b,a})=>Some(Value::Str(format!("#{r:02x}{g:02x}{b:02x}{a:02x}"))),
        _=>None
    }
}
pub fn get(vm:&Vm,e:&Element,key:&str)->Option<Value>{value(vm,prop(e,key)?)}
pub fn number(vm:&Vm,e:&Element,key:&str,default:f64)->f64{
    get(vm,e,key).map(|v|v.num()).unwrap_or(default)
}
pub fn run(vm:&mut Vm,e:&Element,key:&str){
    if let Some(PropValue::Handler(h))=prop(e,key){vm.handler(h)}
}
pub type Locals=Vec<(String,Value)>;
pub fn scoped<T>(vm:&mut Vm,args:&Locals,body:impl FnOnce(&mut Vm)->T)->T{
    if args.is_empty(){return body(vm)}
    let old:Vec<_>=args.iter().map(|(k,v)|vm.values.insert(k.clone(),v.clone())).collect();
    let result=body(vm);
    for ((k,_),v) in args.iter().zip(old).rev(){
        if let Some(v)=v{vm.values.insert(k.clone(),v);}else{vm.values.remove(k);}
    }
    result
}
impl Program {
    pub fn open(path:&Path)->Result<Self,String>{
        let path=path.canonicalize().map_err(|e|e.to_string())?;
        let base=path.parent().ok_or("No project folder")?;
        let mut bytes=0;
        let mut count=0;
        let mut read=|file:&Path|->io::Result<String>{
            let file=file.canonicalize()?;
            count+=1;
            bytes+=file.metadata()?.len();
            if count>2048 || bytes>128<<20 || !file.starts_with(base) || !file.is_file(){
                return Err(io::Error::other("Import outside the application or over budget"))
            }
            let src=std::fs::read_to_string(file)?;
            if src.contains('\0'){return Err(io::Error::other("NUL in source"))}
            Ok(src.replace("\r\n","\n"))
        };
        let src=read(&path).map_err(|e|e.to_string())?;
        let l=loader::load_with(&src,&path,&mut read);
        if !l.warnings.is_empty(){return Err(l.warnings.into_iter().take(8).collect::<Vec<_>>().join("\n"))}
        if let Some(e)=l.entry.errors.first(){return Err(e.message.clone())}
        let app=l.entry.app.unwrap_or_default();
        if app.host.as_ref().is_some_and(|h|!h.trim().is_empty()){return Err("External host unavailable".into())}
        if l.sources.iter().skip(1).any(|p|!ImportKind::from_path(&p.to_string_lossy()).is_mui()){
            return Err("Compiled imports need an explicitly linked native host".into())
        }
        let entry=app.entry.clone().or_else(||l.entry.views.first().map(|v|v.name.clone())).ok_or("Missing entry view")?;
        let mut views=l.components;
        for v in l.entry.views{views.insert(v.name.clone(),v);}
        if !views.contains_key(&entry){return Err(format!("Missing view {entry}"))}
        Ok(Self{entry,views,sources:l.sources,imports:l.entry.imports.len(),app})
    }
    pub fn visit<'a,C:Copy>(&'a self,vm:&mut Vm,root:C,mut f:impl FnMut(&mut Vm,&'a Element,C,&Locals,u64)->Option<C>){
        let mut left=250_000;
        self.walk(&self.views[&self.entry].body,vm,root,&mut Vec::new(),0,1,&mut left,&mut f);
    }
    fn walk<'a,C:Copy>(&'a self,nodes:&'a[Node],vm:&mut Vm,ctx:C,locals:&mut Locals,depth:usize,key:u64,left:&mut usize,f:&mut impl FnMut(&mut Vm,&'a Element,C,&Locals,u64)->Option<C>){
        if depth>80{if vm.diagnostics.len()<32{vm.diagnostics.push("Component recursion limit".into());}return}
        for (i,node) in nodes.iter().enumerate(){
            if *left==0{return} *left-=1;
            let id=key.wrapping_mul(1099511628211).wrapping_add(i as u64+1);
            match node{
                Node::Let{name,value:Some(expr),..}=>{
                    if !vm.values.contains_key(name){let v=vm.eval(expr);vm.values.insert(name.clone(),v);}
                }
                Node::If{cond,cond_raw,then,els,..}=>{
                    let yes=vm.condition(cond,cond_raw);
                    let branch=if yes{then}else{els.as_deref().unwrap_or_default()};
                    self.walk(branch,vm,ctx,locals,depth+1,id^(if yes{1<<63}else{0}),left,f);
                }
                Node::Element(el)=>{
                    if let Some(view)=self.views.get(&el.name){
                        let args:Locals=view.params.iter().enumerate().map(|(i,p)|{
                            let arg=get(vm,el,&p.name).or_else(||if i==0{el.positional.as_ref().map(|e|vm.eval(e))}else{el.positionals_rest.get(i-1).and_then(|v|value(vm,v))})
                                .or_else(||p.default.as_ref().map(|e|vm.eval(e))).unwrap_or(Value::Num(0.));
                            (p.name.clone(),arg)
                        }).collect();
                        let n=locals.len();locals.extend_from_slice(&args);
                        scoped(vm,&args,|vm|self.walk(&view.body,vm,ctx,locals,depth+1,id,left,f));
                        locals.truncate(n);
                    }else if let Some(child)=f(vm,el,ctx,locals,id){
                        if !el.children.is_empty(){self.walk(&el.children,vm,child,locals,depth+1,id,left,f);}
                    }
                }
                _=>{}
            }
        }
    }
}
