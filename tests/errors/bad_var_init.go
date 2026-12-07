// ERROR 7: cannot use value of type int as bool value in variable declaration
package main

import "fmt"

func main() {
	var b bool = 5
	fmt.Println(b)
}
